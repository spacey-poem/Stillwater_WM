// A folder's item page (page.cpp draws every other kind):
//
//   ┌────┐  FOLDER · DOWNLOADS
//   │ 📁 │  Downloads                              (the icon: its Look, a popover)
//   └────┘  ~/  ·  4.2 GB  ·  312 items  ·  Today, 10:42
//           [Open] [Open in new tab] … (the menu's entries, as on every page)
//   What's in it   ████████▓▓▓▓░░░░▒▒   Archives 1.9 GB · Installers 1.1 GB · …
//   Clean up       (a downloads folder) groups, each: Review (its files, ticked) · Move to trash
//   Largest | Recent   its own entries; a click opens that entry's page
//   Inside         the first of its entries, small
//   A project      its git and its build commands (folder_project.hpp; the terminal runs them)
//   A Wine prefix  its Windows, its runner, its programs (a click runs one), winecfg & co. below
//   Photos         the newest pictures and videos, a timeline by month or year, the cameras; its
//                  clean-up: duplicates anywhere in it, old screenshots
//
// What's in it, Largest, Recent and Clean up come from one walk (folder_survey.hpp) on a thread
// of its own, posted as it goes; the page draws what's in so far.
#include "app.hpp"
#include "fsguard.hpp"
#include "spawn.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <thread>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;

std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);  // page.cpp

namespace {
constexpr float kFolderColW = 1040.f;
constexpr float kIconTile = 84.f;
constexpr size_t kCleanListMax = 60;   // files listed under an open group

std::vector<std::string> wrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines) {
    return pageWrapText(ui, s, f, maxW, maxLines);
}

std::string itemsText(size_t n) { return std::to_string(n) + (n == 1 ? " item" : " items"); }

std::string thousands(uint64_t n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

std::string counted(uint64_t n, const char *one, const char *many) { return thousands(n) + " " + (n == 1 ? one : many); }

const char *monthName(int m) {
    static const char *const k[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return m >= 1 && m <= 12 ? k[m - 1] : "";
}

Rgba kindColorOf(const Palette &P, int k) {
    switch (k) {
    case survey::Archives: return P.chartSeries[0];
    case survey::Installers: return P.warningOrange;
    case survey::Videos: return P.chartSeries[1];
    case survey::Images: return P.chartSeries[2];
    case survey::Audio: return P.chartSeries[3];
    case survey::Documents: return P.tertiary;
    case survey::Code: return P.secondary;
    default: return fade(P.outline, 0.8f);
    }
}

// Squarified treemap (Bruls, Huizing, van Wijk): sizes (largest first) into boxes that fill b, each as
// near square as the row allows. A size of 0 gets an empty box.
std::vector<Box> squarify(const std::vector<double> &sizes, Box b) {
    std::vector<Box> out(sizes.size(), Box{b.x, b.y, 0.f, 0.f});
    double total = 0;
    for (double v : sizes) total += std::max(0.0, v);
    if (total <= 0 || b.w <= 0 || b.h <= 0) return out;
    std::vector<double> area;
    for (double v : sizes) area.push_back(std::max(0.0, v) * double(b.w) * double(b.h) / total);
    auto worst = [](double sum, double mn, double mx, double side) {
        const double s2 = sum * sum, w2 = side * side;
        return std::max(w2 * mx / s2, s2 / (w2 * mn));
    };
    double rx = b.x, ry = b.y, rw = b.w, rh = b.h;
    size_t i = 0;
    while (i < area.size() && area[i] <= 0) ++i;
    while (i < area.size()) {
        const double side = std::min(rw, rh);
        size_t j = i + 1;
        double sum = area[i], mn = area[i], mx = area[i];
        while (j < area.size() && area[j] > 0) {
            const double ns = sum + area[j], nmn = std::min(mn, area[j]), nmx = std::max(mx, area[j]);
            if (worst(ns, nmn, nmx, side) > worst(sum, mn, mx, side)) break;
            sum = ns; mn = nmn; mx = nmx;
            ++j;
        }
        if (rw >= rh) {  // a column on the left
            const double cw = sum / rh;
            double y = ry;
            for (size_t k = i; k < j; ++k) {
                const double h = area[k] / cw;
                out[k] = Box{float(rx), float(y), float(cw), float(h)};
                y += h;
            }
            rx += cw; rw -= cw;
        } else {  // a row on top
            const double chh = sum / rw;
            double x = rx;
            for (size_t k = i; k < j; ++k) {
                const double w = area[k] / chh;
                out[k] = Box{float(x), float(ry), float(w), float(chh)};
                x += w;
            }
            ry += chh; rh -= chh;
        }
        i = j;
        while (i < area.size() && area[i] <= 0) ++i;
    }
    return out;
}

std::string monthYear(int64_t t) {
    const time_t v = time_t(t);
    struct tm lt{};
    localtime_r(&v, &lt);
    return std::string(monthName(lt.tm_mon + 1)) + " " + std::to_string(lt.tm_year + 1900);
}
}  // namespace

void App::pageResetFolder() {
    page_.lookOpen = false;
    page_.cleanOpen.clear();
    page_.cleanSkip.clear();
    page_.tidyByDate = false;
    if (focus_ >= 7 && focus_ <= 10) focus(0);  // a document page's field (its note is kept)
    page_.docUi = {};
}

void App::pageOpenInside(const std::string &dir, const std::string &path) {
    page_.open = false;
    page_.shownPath.clear();
    ui_.snap("page/t", 0.f);
    navigateTo(dir);
    for (size_t i = 0; i < fsModel_.items().size(); ++i)
        if (fsModel_.items()[i].path == path) { openPage(int(i), false); break; }
}

// ── The survey, off the window's thread ──

void App::requestSurvey(const FileItem &f) {
    if (f.path.empty() || f.path[0] != '/' || inArchive() || inTrashView()) return;
    const std::string key = f.path + "\n" + std::to_string(f.mtimeSec) + "\n" + (showHidden_ ? "h" : "");
    std::shared_ptr<ItemPage::SurveyBox> old = page_.survey;
    if (old) {
        std::lock_guard lk(old->mu);
        if (old->key == key) return;
    }
    auto box = std::make_shared<ItemPage::SurveyBox>();
    box->key = key;
    // The same folder again (it changed): its old numbers stay up until the new walk posts
    if (old) {
        old->cancel = true;
        std::lock_guard lk(old->mu);
        if (old->key.compare(0, f.path.size() + 1, f.path + "\n") == 0) {
            box->res = old->res;
            box->have = old->have;
        }
    }
    page_.survey = box;
    survey::Options o;
    o.hidden = showHidden_;
    o.downloadsDir = FsModel::xdgDir("DOWNLOAD");
    o.picturesDir = FsModel::xdgDir("PICTURES");
    o.videosDir = FsModel::xdgDir("VIDEOS");
    o.installed = [](const std::string &pkg) -> std::string {
        const Packages::Info pi = Packages::inspectFile(pkg);
        if (!pi.read || !pi.installed || pi.compare > 0) return {};
        return pi.compare == 0 ? "installed, this version" : "installed " + pi.installedVersion;
    };
    std::thread([box, o, path = f.path, wake = wakeFn()]() mutable {
        if (fsguard::stuck(path)) return;
        o.shallow = fsguard::slowReads(path);
        o.cancelled = [box] { return box->cancel.load(); };
        o.progress = [box, &wake](const survey::Result &partial) {
            {
                std::lock_guard lk(box->mu);
                if (box->cancel) return;
                // Clean-up comes last: the old one stands until then
                std::vector<survey::Group> keep;
                uint64_t keepBytes = 0;
                const bool keepDl = box->res.downloadsLike;
                if (!partial.done) { keep = std::move(box->res.cleanup); keepBytes = box->res.cleanupBytes; }
                box->res = partial;
                if (!partial.done) {
                    box->res.cleanup = std::move(keep);
                    box->res.cleanupBytes = keepBytes;
                    box->res.downloadsLike = box->res.downloadsLike || keepDl;
                }
                box->have = true;
            }
            wake();
        };
        survey::Result r = survey::run(path, o);
        if (!r.done || box->cancel) return;
        {
            std::lock_guard lk(box->mu);
            box->res = std::move(r);
            box->have = true;
        }
        wake();
    }).detach();
}

// ── The project (folder_project.hpp), off the window's thread ──

void App::requestProject(const std::string &dir, bool again) {
    std::shared_ptr<ItemPage::ProjectBox> box = page_.project;
    if (box) {
        std::lock_guard lk(box->mu);
        if (box->path == dir && (!again || box->reading)) return;
    }
    if (!box || [&] { std::lock_guard lk(box->mu); return box->path != dir; }()) {
        box = std::make_shared<ItemPage::ProjectBox>();
        box->path = dir;
        page_.project = box;
        // What's at its top is read at once (no git): the header and the Run card don't wait
        project::Info quick = project::read(dir, {}, false);
        std::lock_guard lk(box->mu);
        box->info = std::move(quick);
        box->have = true;
    }
    {
        std::lock_guard lk(box->mu);
        if (!box->info.git.repo) return;  // nothing more to ask
        box->reading = true;
    }
    std::thread([box, dir, wake = wakeFn()] {
        project::Info info = project::read(dir, [](const std::vector<std::string> &argv, std::string *out) { return runWait(argv, out); });
        {
            std::lock_guard lk(box->mu);
            box->info = std::move(info);
            box->have = true;
            box->reading = false;
        }
        wake();
    }).detach();
}

// ── A Wine prefix (folder_wine.hpp), off the window's thread ──

void App::requestWine(const std::string &dir) {
    if (page_.wine) {
        std::lock_guard lk(page_.wine->mu);
        if (page_.wine->path == dir) return;
    }
    auto box = std::make_shared<ItemPage::WineBox>();
    box->path = dir;
    page_.wine = box;
    if (!wineprefix::isPrefix(dir)) { box->have = true; return; }  // two stats: no thread for a plain folder
    std::thread([box, dir, wake = wakeFn()] {
        if (fsguard::stuck(dir)) return;
        wineprefix::Info info = wineprefix::read(dir);
        {
            std::lock_guard lk(box->mu);
            box->info = std::move(info);
            box->have = true;
        }
        wake();
    }).detach();
}

void App::openPhoto(size_t k) {
    std::vector<std::string> paths;
    if (page_.survey) {
        std::lock_guard lk(page_.survey->mu);
        for (const auto &e : page_.survey->res.media.latest) paths.push_back(e.path);
    }
    if (k >= paths.size()) return;
    mediaViewer_.open(paths[k], {}, paths, true);
    dirty_ = true;
}

// ── Clicks ──

bool App::folderPageButton(const kit::Event &e, int idx) {
    std::string tail;
    const auto &items = fsModel_.items();
    if (e.is("page/look")) { page_.lookOpen = !page_.lookOpen; return true; }
    // The project's cards: a command into the page's terminal, git's status read again
    auto projectInfo = [&]() -> project::Info {
        if (!page_.project) return {};
        std::lock_guard lk(page_.project->mu);
        return page_.project->info;
    };
    if (e.under("page/proj/run/", &tail)) {
        const auto pi = projectInfo();
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < pi.commands.size()) pageTermRun(pi.commands[k].command);
        return true;
    }
    if (e.under("page/git/change/", &tail)) {
        const auto pi = projectInfo();
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < pi.git.changes.size()) {
            const auto &c = pi.git.changes[k];
            // ":/" is git's "from the repository's top"
            std::string q = ":/" + c.path;
            std::string quoted = "'";
            for (char ch : q) quoted += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
            quoted += "'";
            pageTermRun(c.code == "??" ? "git status --short -- " + quoted : "git diff HEAD -- " + quoted);
        }
        return true;
    }
    if (e.is("page/git/status")) { pageTermRun("git status"); return true; }
    // A Wine prefix: its programs, its tools (in the terminal), its C: drive
    auto wineInfo = [&]() -> wineprefix::Info {
        if (!page_.wine) return {};
        std::lock_guard lk(page_.wine->mu);
        return page_.wine->info;
    };
    if (e.under("page/wine/prog/", &tail)) {
        const auto wi = wineInfo();
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < wi.programs.size()) runWindowsProgram(wi.programs[k].exe);
        return true;
    }
    if (e.under("page/wine/tool/", &tail)) {
        if (idx < 0) return true;
        const std::string dir = items[size_t(idx)].path;
        const auto wi = wineInfo();
        const std::string tool = tail == "cfg" ? "winecfg" : tail == "reg" ? "regedit" : tail == "kill" ? "wineserver -k" : "";
        const std::string cmd = tool.empty() ? std::string() : wineprefix::toolCommand(dir, wi, tool);
        if (cmd.empty()) toastError(wi.proton ? "Proton needs umu-run and a Proton build" : "Wine isn’t installed");
        else pageTermRun(cmd);
        return true;
    }
    if (e.is("page/wine/drive")) {
        if (idx < 0) return true;
        const std::string drive = items[size_t(idx)].path + "/drive_c";
        page_.open = false;
        page_.shownPath.clear();
        ui_.snap("page/t", 0.f);
        navigateTo(drive);
        return true;
    }
    if (e.is("page/tidy/kind") || e.is("page/tidy/date")) { page_.tidyByDate = e.is("page/tidy/date"); return true; }
    if (e.is("page/tidy/go")) {
        if (idx >= 0) pageTidy(items[size_t(idx)].path);
        return true;
    }
    if (e.under("page/map/", &tail) || e.under("page/bigfile/", &tail)) {
        const bool file = e.under("page/bigfile/");
        std::string dir, path;
        if (page_.survey && idx >= 0) {
            std::lock_guard lk(page_.survey->mu);
            const auto &b = page_.survey->res.big;
            const size_t i = size_t(std::atoi(tail.c_str()));
            const size_t sl = tail.find('/');
            if (file) {
                if (i < b.files.size()) { path = b.files[i].path; dir = std::filesystem::path(path).parent_path().string(); }
            } else if (i < b.top.size()) {
                if (sl == std::string::npos) { path = b.top[i].path; dir = items[size_t(idx)].path; }
                else {
                    const size_t j = size_t(std::atoi(tail.c_str() + sl + 1));
                    for (const auto &in : b.inside)
                        if (in.first == b.top[i].path && j < in.second.size()) { path = in.second[j].path; dir = in.first; }
                }
            }
        }
        if (!path.empty()) pageOpenInside(dir, path);
        return true;
    }
    if (e.under("page/photo/", &tail)) {
        if (std::isdigit(static_cast<unsigned char>(tail[0]))) openPhoto(size_t(std::atoi(tail.c_str())));
        return true;
    }
    if (e.is("page/git/refresh")) {
        if (idx >= 0) requestProject(items[size_t(idx)].path, true);
        return true;
    }
    if (e.under("page/look/")) return true;  // the popover's card
    if (e.under("page/clean/review/", &tail)) {
        page_.cleanOpen = page_.cleanOpen == tail ? std::string() : tail;
        return true;
    }
    auto group = [&](const std::string &id) -> std::vector<survey::Entry> {
        if (!page_.survey) return {};
        std::lock_guard lk(page_.survey->mu);
        for (const auto &g : page_.survey->res.cleanup)
            if (g.id == id) return g.items;
        return {};
    };
    if (e.under("page/clean/tick/", &tail)) {
        const size_t sl = tail.find('/');
        if (sl == std::string::npos) return true;
        const auto files = group(tail.substr(0, sl));
        const size_t k = size_t(std::atoi(tail.c_str() + sl + 1));
        if (k < files.size()) {
            const std::string &p = files[k].path;
            if (!page_.cleanSkip.erase(p)) page_.cleanSkip.insert(p);
        }
        return true;
    }
    if (e.under("page/clean/trash/", &tail)) {
        std::vector<std::string> paths;
        for (const auto &en : group(tail))
            if (!page_.cleanSkip.count(en.path)) paths.push_back(en.path);
        if (paths.empty()) { toastInfo("Nothing ticked"); return true; }
        trashPaths(paths);
        // Off the card at once; the walk that follows the folder's change counts again
        if (page_.survey) {
            std::lock_guard lk(page_.survey->mu);
            auto &res = page_.survey->res;
            const std::set<std::string> gone(paths.begin(), paths.end());
            for (auto &g : res.cleanup) {
                std::erase_if(g.items, [&](const survey::Entry &x) {
                    if (!gone.count(x.path)) return false;
                    g.bytes -= std::min(g.bytes, x.bytes);
                    res.cleanupBytes -= std::min(res.cleanupBytes, x.bytes);
                    return true;
                });
            }
            std::erase_if(res.cleanup, [](const survey::Group &g) { return g.items.empty(); });
        }
        if (page_.cleanOpen == tail) page_.cleanOpen.clear();
        return true;
    }
    const bool big = e.under("page/big/", &tail);
    if (big || e.under("page/new/", &tail)) {
        std::string path;
        if (page_.survey) {
            std::lock_guard lk(page_.survey->mu);
            const auto &list = big ? page_.survey->res.largest : page_.survey->res.recent;
            const size_t k = size_t(std::atoi(tail.c_str()));
            if (k < list.size()) path = list[k].path;
        }
        if (!path.empty() && idx >= 0) pageOpenInside(items[size_t(idx)].path, path);
        return true;
    }
    return false;
}

// ── Drawing ──

// The Git card and the Run card, side by side when there's room. Returns the bottom.
float App::drawProjectCards(const project::Info &pi, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const std::string pre = live ? "" : "peek/";
    const bool hasGit = pi.git.repo, hasRun = !pi.commands.empty();
    const bool two = hasGit && hasRun && w >= 720.f;
    const float gap = 16.f, cp = 20.f;
    const float gw = two ? (w - gap) * 0.5f : w;
    const float rw = two ? (w - gap) * 0.5f : w;
    auto chip = [&](float cx, float cy, const std::string &t, Rgba bg, Rgba fg) {
        const float cw = textWidth(ui_, t, type::labelMedium) + 20.f;
        fill(ui_, {cx, cy, cw, 26.f}, 8.f, bg);
        text(ui_, t, cx + 10.f, midBaseline(ui_, type::labelMedium, cy, 26.f), type::labelMedium, fg);
        return cw;
    };

    // ── Run: laid out first (its height may set the Git card's) ──
    struct Pill { size_t k; float x, y, w; };
    std::vector<Pill> pills;
    float runH = 0.f;
    if (hasRun) {
        const float inner = rw - cp * 2.f;
        float px = 0.f, py = 0.f;
        for (size_t k = 0; k < pi.commands.size(); ++k) {
            PillSpec ps{.text = pi.commands[k].label, .icon = "play_arrow", .variant = PillVariant::Tonal, .compact = true};
            const float pw = std::min(inner, pillWidth(ui_, ps));
            if (px > 0.f && px + pw > inner) { px = 0.f; py += 32.f + 8.f; }
            pills.push_back({k, px, py, pw});
            px += pw + 8.f;
        }
        runH = cp + 26.f + 22.f + 10.f + py + 32.f + cp;
    }

    // ── Git: its height ──
    const size_t shownChanges = std::min<size_t>(pi.git.changes.size(), 5);
    float gitH = 0.f;
    if (hasGit) {
        gitH = cp + 26.f + 10.f + 26.f + 12.f;
        if (!pi.git.trusted || pi.git.error) gitH += 3.f * 19.f + 10.f + 32.f;
        else {
            gitH += float(shownChanges) * 28.f;
            if (pi.git.changes.size() > shownChanges || pi.git.changed > pi.git.changes.size()) gitH += 26.f;
            if (!pi.git.lastSubject.empty()) gitH += 30.f;
        }
        gitH += cp - 6.f;
    }
    if (two) gitH = runH = std::max(gitH, runH);

    float bottom = y;
    if (hasGit) {
        const Box card{x, y, gw, gitH};
        fill(ui_, card, 20.f, cardFill);
        text(ui_, "Git", card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
        if (live) {
            iconButton(ui_, "page/git/refresh", card.right() - cp - 28.f, card.y + cp - 6.f,
                       {.icon = "refresh", .size = 32, .radius = 16, .zoomHover = true, .tip = "Read git’s status again"});
        }
        bool reading = false;
        if (page_.project) { std::lock_guard lk(page_.project->mu); reading = page_.project->reading; }
        if (reading) text(ui_, "reading…", card.right() - cp - 40.f, card.y + cp + 14.f, type::bodySmall, muted, Align::Right);
        float cy = card.y + cp + 26.f + 10.f;
        float cx = card.x + cp;
        const std::string branch = pi.git.branch.empty() ? "detached at " + pi.git.head : pi.git.branch;
        cx += chip(cx, cy, branch, fade(P.primary, 0.16f), P.primary) + 8.f;
        if (pi.git.trusted && !pi.git.error && !reading) {
            if (pi.git.changed == 0) cx += chip(cx, cy, "No changes", fade(P.chartSeries[2], 0.18f), P.colorOnSurface) + 8.f;
            else cx += chip(cx, cy, std::to_string(pi.git.changed) + " changed", fade(P.warningOrange, 0.18f), P.warningOrange) + 8.f;
            if (!pi.git.upstream.empty()) {
                std::string ab;
                if (pi.git.ahead) ab += "↑ " + std::to_string(pi.git.ahead) + " to push";
                if (pi.git.behind) ab += std::string(ab.empty() ? "" : "  ") + "↓ " + std::to_string(pi.git.behind) + " to pull";
                if (ab.empty()) ab = "Up to date with " + pi.git.upstream;
                if (cx + textWidth(ui_, ab, type::labelMedium) + 20.f < card.right() - cp)
                    cx += chip(cx, cy, ab, P.surfaceContainerHighest, P.colorOnSurface) + 8.f;
            } else if (cx + 120.f < card.right() - cp) {
                chip(cx, cy, "No upstream", P.surfaceContainerHighest, muted);
            }
        }
        cy += 26.f + 12.f;
        const float inner = gw - cp * 2.f;
        if (!pi.git.trusted || pi.git.error) {
            const std::string why = pi.git.error ? "Git couldn’t read this repository (it may belong to another account, or be damaged)."
                                                 : pi.git.why + " So git wasn’t asked about its changes here: nothing it names has run.";
            const auto wl = wrapText(ui_, why, type::bodyMedium, inner, 3);
            kit::lines(ui_, wl, card.x + cp, cy + 14.f, 19.f, type::bodyMedium, muted);
            cy += 3.f * 19.f + 10.f;
            pillButton(ui_, pre + "page/git/status", card.x + cp, cy,
                       {.text = "git status in the terminal", .icon = "terminal", .variant = PillVariant::Tonal, .compact = true, .enabled = live});
        } else {
            for (size_t k = 0; k < shownChanges; ++k) {
                const auto &c = pi.git.changes[k];
                const Box rb{card.x + cp - 8.f, cy, inner + 16.f, 28.f};
                if (live) {
                    const std::string id = "page/git/change/" + std::to_string(k);
                    stateLayer(ui_, id, rb, 8.f, P.colorOnSurface, {.zoomHover = false});
                    ui_.tip(id, c.code == "??" ? "Not in git yet" : "git diff in the terminal");
                }
                const Rgba cc = c.code == "M" ? P.warningOrange : (c.code == "A" || c.code == "R") ? P.chartSeries[2]
                              : (c.code == "D" || c.code == "U") ? P.errorColor : muted;
                text(ui_, c.code, card.x + cp + 10.f, midBaseline(ui_, type::labelLarge, cy, 28.f), type::labelLarge, cc, Align::Center);
                const float sw = c.staged ? textWidth(ui_, "staged", type::bodySmall) + 8.f : 0.f;
                if (c.staged) text(ui_, "staged", card.x + cp + inner, midBaseline(ui_, type::bodySmall, cy, 28.f), type::bodySmall, muted, Align::Right);
                text(ui_, elided(ui_, c.path, type::bodyMedium, inner - 34.f - sw), card.x + cp + 30.f, midBaseline(ui_, type::bodyMedium, cy, 28.f),
                     type::bodyMedium, P.colorOnSurface);
                cy += 28.f;
            }
            if (pi.git.changed > shownChanges) {
                pillButton(ui_, pre + "page/git/status", card.x + cp - 8.f, cy - 2.f,
                           {.text = "and " + std::to_string(pi.git.changed - shownChanges) + " more: git status", .variant = PillVariant::Text,
                            .compact = true, .enabled = live});
                cy += 26.f;
            }
            if (!pi.git.lastSubject.empty()) {
                cy += 6.f;
                const std::string last = "Last commit " + pi.git.lastWhen + ": “" + pi.git.lastSubject + "”" +
                                         (pi.git.lastAuthor.empty() ? "" : "  ·  " + pi.git.lastAuthor);
                text(ui_, elided(ui_, last, type::bodySmall, inner), card.x + cp, cy + 16.f, type::bodySmall, muted);
            }
        }
        bottom = card.bottom();
    }
    if (hasRun) {
        const Box card{two ? x + gw + gap : x, two || !hasGit ? y : bottom + gap, rw, runH};
        fill(ui_, card, 20.f, cardFill);
        text(ui_, "Run in the terminal", card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
        std::vector<std::string> froms;
        for (const auto &c : pi.commands)
            if (std::find(froms.begin(), froms.end(), c.from) == froms.end()) froms.push_back(c.from);
        std::string fromText = "From ";
        for (size_t k = 0; k < froms.size(); ++k) fromText += (k ? ", " : "") + froms[k];
        fromText += ". A click runs it below.";
        text(ui_, elided(ui_, fromText, type::bodySmall, rw - cp * 2.f), card.x + cp, card.y + cp + 26.f + 16.f, type::bodySmall, muted);
        const float py0 = card.y + cp + 26.f + 22.f + 10.f;
        for (const auto &p : pills) {
            const auto &c = pi.commands[p.k];
            PillSpec ps{.text = c.label, .icon = "play_arrow", .variant = PillVariant::Tonal, .compact = true, .enabled = live, .width = p.w};
            const std::string id = pre + "page/proj/run/" + std::to_string(p.k);
            pillButton(ui_, id, card.x + cp + p.x, py0 + p.y, ps);
            if (live) ui_.tip(id, "Runs “" + c.command + "” in this folder");
        }
        bottom = std::max(bottom, card.bottom());
    }
    return bottom;
}

// A Wine prefix: what Windows it is, with what; its programs (a click runs one), its tools. Returns the bottom.
float App::drawWineCard(const std::string &dir, const wineprefix::Info &wi, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const std::string pre = live ? "" : "peek/";
    const float cp = 20.f, inner = w - cp * 2.f;
    const float gap = 8.f;
    const int cols = std::max(1, int((inner + gap) / (230.f + gap)));
    const float tw = (inner - gap * float(cols - 1)) / float(cols), th = 56.f;
    const size_t n = wi.programs.size();
    const int rows = n ? int((n + size_t(cols) - 1) / size_t(cols)) : 0;
    const bool canRun = !wineprefix::toolCommand(dir, wi, "winecfg").empty();
    float h = cp + 26.f + 10.f + 26.f + 16.f;                    // title, chips
    h += n ? float(rows) * (th + gap) - gap + 14.f : 40.f;       // programs, or why none
    h += 32.f + 14.f + 18.f + cp - 6.f;                          // tools, footnote
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, wi.proton ? "Windows, with Proton" : "Windows, with Wine", card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
    text(ui_, n ? counted(n, "program", "programs") + (wi.fromMenu ? " in its Start menu" : " in Program Files") : "", card.right() - cp,
         card.y + cp + 14.f, type::bodySmall, muted, Align::Right);
    float cx = card.x + cp, cy = card.y + cp + 26.f + 10.f;
    auto chip = [&](const std::string &t, Rgba bg, Rgba fg) {
        if (t.empty()) return;
        const float cw = textWidth(ui_, t, type::labelMedium) + 20.f;
        if (cx + cw > card.right() - cp) return;
        fill(ui_, {cx, cy, cw, 26.f}, 8.f, bg);
        text(ui_, t, cx + 10.f, midBaseline(ui_, type::labelMedium, cy, 26.f), type::labelMedium, fg);
        cx += cw + 8.f;
    };
    chip(wi.windows.empty() ? std::string("Windows") : wi.windows, fade(P.primary, 0.16f), P.primary);
    chip(wi.arch, P.surfaceContainerHighest, P.colorOnSurface);
    chip(wi.runnerLabel, P.surfaceContainerHighest, P.colorOnSurface);
    cy += 26.f + 16.f;

    if (n) {
        for (size_t k = 0; k < n; ++k) {
            const auto &pg = wi.programs[k];
            const Box tb{card.x + cp + float(int(k) % cols) * (tw + gap), cy + float(int(k) / cols) * (th + gap), tw, th};
            fill(ui_, tb, 14.f, P.windowBody);
            const std::string id = pre + "page/wine/prog/" + std::to_string(k);
            if (live) {
                stateLayer(ui_, id, tb, 14.f, P.colorOnSurface, {.zoomHover = false});
                ui_.tip(id, "Run “" + pg.name + "”");
            }
            bool wake = false;
            const auto th0 = thumbCache_.get(pg.exe, "application/x-ms-dos-executable", pg.mtime, pg.size, wake);
            if (wake) dirty_ = true;
            const Box ib{tb.x + 10.f, tb.cy() - 18.f, 36.f, 36.f};
            if (th0.image && th0.image->width() > 0) {
                SkCanvas *c = ui_.canvas();
                SkPaint pt;
                c->drawImageRect(th0.image, ib.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &pt);
            } else {
                fill(ui_, ib, 10.f, fade(P.primary, 0.14f));
                glyph(ui_, "window", ib.cx(), ib.cy(), 20, P.primary);
            }
            const float tx = ib.right() + 12.f, tww = tb.right() - 10.f - tx;
            text(ui_, elided(ui_, pg.name, type::titleSmall, tww), tx, tb.y + 24.f, type::titleSmall, P.colorOnSurface);
            text(ui_, elided(ui_, pg.where, type::bodySmall, tww), tx, tb.y + 42.f, type::bodySmall, muted);
        }
        cy += float(rows) * (th + gap) - gap + 14.f;
    } else {
        text(ui_, elided(ui_, "Nothing installed in it yet: its Start menu and Program Files have no programs.", type::bodyMedium, inner),
             card.x + cp, cy + 18.f, type::bodyMedium, muted);
        cy += 40.f;
    }

    // Its tools: in the terminal below (their output stays in sight), and its C: drive
    float px = card.x + cp;
    auto pill = [&](const std::string &tid, const std::string &label, const char *icon, bool enabled, const std::string &tip, bool destructive = false) {
        PillSpec ps{.text = label, .icon = icon, .variant = PillVariant::Tonal, .destructive = destructive, .compact = true, .enabled = live && enabled};
        const float pw = pillWidth(ui_, ps);
        if (px + pw > card.right() - cp) return;
        pillButton(ui_, pre + tid, px, cy, ps);
        if (live) ui_.tip(pre + tid, tip);
        px += pw + 8.f;
    };
    pill("page/wine/drive", "Open C:", "folder_open", true, "Its drive_c folder");
    pill("page/wine/tool/cfg", "Wine settings", "settings", canRun, "winecfg, in the terminal below");
    pill("page/wine/tool/reg", "Registry", "account_tree", canRun, "regedit, in the terminal below");
    pill("page/wine/tool/kill", "Stop its programs", "stop_circle", canRun, "wineserver -k: ends everything running in this prefix", true);
    cy += 32.f + 14.f;
    std::string foot = canRun ? "A program runs in this prefix with " + (wi.runner.empty() ? wi.runnerLabel : FsModel::collapseHome(wi.runner)) +
                                    ". What it prints: ~/.local/state/stillwater/windows."
                              : (wi.proton ? "Proton isn’t here: running needs umu-run and a Proton build." : "Wine isn’t installed: nothing here can run.");
    text(ui_, elided(ui_, foot, type::bodySmall, inner), card.x + cp, cy + 12.f, type::bodySmall, muted);
    return card.bottom();
}

// Photos: the newest, a timeline, the cameras. Returns the bottom.
float App::drawPhotoCard(const survey::Media &m, float x, float y, float w, bool live, bool front) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const std::string pre = live ? "" : "peek/";
    const float cp = 20.f, inner = w - cp * 2.f, gap = 6.f;
    const int cols = std::max(2, int((inner + gap) / (124.f + gap)));
    const float ts = (inner - gap * float(cols - 1)) / float(cols);
    const size_t shown = std::min(m.latest.size(), size_t(cols) * 2);
    const int rows = shown ? int((shown + size_t(cols) - 1) / size_t(cols)) : 0;

    // The timeline's buckets: months over 2½ years or less, else years
    struct Bucket { int key; uint32_t n; };
    std::vector<Bucket> buckets;
    bool byYear = false;
    if (!m.months.empty()) {
        const int first = m.months.front().first, last = m.months.back().first;
        const int span = (last / 100 - first / 100) * 12 + (last % 100 - first % 100) + 1;
        byYear = span > 30;
        if (byYear) {
            for (int yy = first / 100; yy <= last / 100; ++yy) buckets.push_back({yy, 0});
            for (const auto &[ym, c] : m.months) buckets[size_t(ym / 100 - first / 100)].n += c;
        } else {
            for (int k = 0, ym = first; k < span; ++k) {
                buckets.push_back({ym, 0});
                ym = ym % 100 == 12 ? (ym / 100 + 1) * 100 + 1 : ym + 1;
            }
            for (const auto &[ym, c] : m.months) buckets[size_t((ym / 100 - first / 100) * 12 + (ym % 100 - first % 100))].n += c;
        }
    }
    const bool timeline = buckets.size() >= 2;
    const float tlH = 58.f;

    float h = cp + 26.f + 22.f + 12.f;
    if (shown) h += float(rows) * (ts + gap) - gap + 18.f;
    else h += 30.f;
    if (timeline) h += 18.f + tlH + 22.f;
    h += cp - 10.f;
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, cardFill);

    const char *title = m.videos == 0 ? "Photos" : m.photos == 0 ? "Videos" : "Photos and videos";
    text(ui_, title, card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
    std::string counts;
    if (m.photos) counts += counted(m.photos, "photo", "photos") + " · " + FsModel::formatSize(int64_t(m.photoBytes), false);
    if (m.videos) counts += (counts.empty() ? "" : "   ") + counted(m.videos, "video", "videos") + " · " + FsModel::formatSize(int64_t(m.videoBytes), false);
    text(ui_, elided(ui_, counts, type::bodySmall, inner * 0.6f), card.right() - cp, card.y + cp + 14.f, type::bodySmall, muted, Align::Right);
    // When, and by what
    std::string line;
    if (m.dated && m.first) {
        const std::string a = monthYear(m.first), b = monthYear(m.last);
        line = a == b ? "Taken in " + a : "Taken " + a + " – " + b;
        for (const auto &[cam, c] : m.cameras) line += "  ·  " + cam + " " + thousands(c);
        if (m.screenshots) line += "  ·  " + counted(m.screenshots, "screenshot", "screenshots");
    } else {
        line = "Reading when each was taken…";
    }
    text(ui_, elided(ui_, line, type::bodyMedium, inner), card.x + cp, card.y + cp + 26.f + 16.f, type::bodyMedium, muted);
    float cy = card.y + cp + 26.f + 22.f + 12.f;

    // The newest, square, cropped to fill; a video marked
    const int64_t now = int64_t(std::time(nullptr));
    for (size_t k = 0; k < shown; ++k) {
        const auto &e = m.latest[k];
        const Box tb{card.x + cp + float(int(k) % cols) * (ts + gap), cy + float(int(k) / cols) * (ts + gap), ts, ts};
        fill(ui_, tb, 10.f, P.surfaceContainerHighest);
        bool drew = false;
        if (front) {
            bool wake = false;
            const auto th = thumbCache_.get(e.path, "", e.mtime, int64_t(e.bytes), wake);
            if (wake) dirty_ = true;
            if (th.image && th.image->width() > 0 && th.image->height() > 0) {
                const float iw = float(th.image->width()), ih = float(th.image->height());
                const float sc = std::max(tb.w / iw, tb.h / ih);
                const Box d{tb.cx() - iw * sc / 2.f, tb.cy() - ih * sc / 2.f, iw * sc, ih * sc};
                SkCanvas *c = ui_.canvas();
                c->save();
                c->clipRRect(SkRRect::MakeRectXY(tb.sk(), 10.f, 10.f), true);
                SkPaint pt;
                c->drawImageRect(th.image, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &pt);
                c->restore();
                drew = true;
                if (live) heroRects_[e.path] = tb;  // the viewer grows from here
            }
        }
        if (!drew) glyph(ui_, e.kind == survey::Videos ? "movie" : "image", tb.cx(), tb.cy(), 26, fade(muted, 0.6f));
        if (e.kind == survey::Videos) {
            circle(ui_, tb.x + 18.f, tb.bottom() - 18.f, 12.f, Rgba{0.f, 0.f, 0.f, 0.55f});
            glyph(ui_, "play_arrow", tb.x + 18.f, tb.bottom() - 18.f, 16, Rgba{1.f, 1.f, 1.f, 1.f});
        }
        const std::string id = pre + "page/photo/" + std::to_string(k);
        if (live) {
            stateLayer(ui_, id, tb, 10.f, P.colorOnSurface, {.zoomHover = true});
            ui_.tip(id, e.name + " · " + survey::ago(e.taken, now));
        }
    }
    if (shown) cy += float(rows) * (ts + gap) - gap + 18.f;
    else {
        text(ui_, "…", card.x + cp, cy + 16.f, type::bodyMedium, muted);
        cy += 30.f;
    }

    // The timeline: how many were taken each month (or year)
    if (timeline) {
        text(ui_, byYear ? "By year" : "By month", card.x + cp, cy + 12.f, type::labelLarge, P.colorOnSurface);
        cy += 18.f;
        uint32_t top = 1;
        for (const auto &b : buckets) top = std::max(top, b.n);
        const float bw = std::min(36.f, inner / float(buckets.size()));
        const float barW = std::max(2.f, bw - (bw > 8.f ? 3.f : 1.f));
        float lastLabelRight = -1e9f;
        for (size_t i = 0; i < buckets.size(); ++i) {
            const auto &b = buckets[i];
            const float bx = card.x + cp + float(i) * bw;
            const float bh = b.n ? std::max(3.f, (tlH - 4.f) * float(b.n) / float(top)) : 1.5f;
            fill(ui_, {bx, cy + tlH - bh, barW, bh}, std::min(3.f, barW / 2.f), b.n ? P.chartSeries[2] : fade(P.outline, 0.4f));
            const std::string tip = (byYear ? std::to_string(b.key) : std::string(monthName(b.key % 100)) + " " + std::to_string(b.key / 100)) +
                                    ": " + counted(b.n, "item", "items");
            const std::string id = pre + "page/photo/when/" + std::to_string(i);
            if (live) {
                ui_.hit(id, {bx, cy, bw, tlH}, 0.f, kNoHover);
                ui_.tip(id, tip);
            }
            // a label at each year (months), or each year with room for it
            std::string lab;
            if (byYear) lab = std::to_string(b.key);
            else if (i == 0 || b.key % 100 == 1) lab = std::string(i == 0 && b.key % 100 != 1 ? monthName(b.key % 100) : "") +
                                                     (i == 0 && b.key % 100 != 1 ? " " : "") + std::to_string(b.key / 100);
            if (!lab.empty() && bx >= lastLabelRight + 8.f) {
                text(ui_, lab, bx, cy + tlH + 16.f, type::labelSmall, muted);
                lastLabelRight = bx + textWidth(ui_, lab, type::labelSmall);
            }
        }
        cy += tlH + 22.f;
    }
    return card.bottom();
}

// A very large folder: a size map of its entries (inside its biggest folders, theirs), the largest files anywhere
float App::drawBigCard(const survey::Big &b, uint64_t total, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const std::string pre = live ? "" : "peek/";
    const float cp = 20.f, inner = w - cp * 2.f;
    const float mapH = std::clamp(inner * 0.36f, 220.f, 340.f);
    const bool two = inner >= 680.f;
    const size_t nf = b.files.size();
    const size_t fileRows = two ? (nf + 1) / 2 : nf;
    const float rowH = 30.f;
    float h = cp + 30.f + mapH + (nf ? 20.f + 24.f + float(fileRows) * rowH : 0.f) + cp - 4.f;
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, "Where the space goes", card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
    text(ui_, "a click opens its page", card.right() - cp, card.y + cp + 14.f, type::bodySmall, muted, Align::Right);

    // The map: its largest entries, the rest as one box
    std::vector<double> sizes;
    uint64_t shownBytes = 0;
    for (const auto &e : b.top) { sizes.push_back(double(e.bytes)); shownBytes += e.bytes; }
    const uint64_t rest = total > shownBytes ? total - shownBytes : 0;
    if (rest > 0) sizes.push_back(double(rest));
    const Box map{card.x + cp, card.y + cp + 30.f, inner, mapH};
    const auto boxes = squarify(sizes, map);
    const Rgba folderTones[] = {P.primary, P.tertiary, P.secondary, P.chartSeries[0], P.chartSeries[1], P.chartSeries[3]};
    const float gap = 2.f;
    auto pct = [&](uint64_t v) {
        const double p = total ? 100.0 * double(v) / double(total) : 0.0;
        char buf[16];
        std::snprintf(buf, sizeof buf, p >= 10 ? "%.0f%%" : "%.1f%%", p);
        return std::string(buf);
    };
    auto boxLabel = [&](Box bx, const std::string &name, uint64_t bytes, Font f, Rgba col, bool second) {
        if (bx.w < 54.f || bx.h < 24.f) return;
        text(ui_, elided(ui_, name, f, bx.w - 14.f), bx.x + 7.f, bx.y + 17.f, f, col);
        if (second && bx.h >= 42.f) text(ui_, elided(ui_, FsModel::formatSize(int64_t(bytes), false), type::bodySmall, bx.w - 14.f),
                                         bx.x + 7.f, bx.y + 34.f, type::bodySmall, fade(col, 0.8f));
    };
    for (size_t i = 0; i < boxes.size(); ++i) {
        const Box bx{boxes[i].x + gap / 2.f, boxes[i].y + gap / 2.f, boxes[i].w - gap, boxes[i].h - gap};
        if (bx.w <= 1.f || bx.h <= 1.f) continue;
        if (i >= b.top.size()) {  // the rest
            fill(ui_, bx, 8.f, fade(P.outline, 0.18f));
            boxLabel(bx, "Everything else", rest, type::labelMedium, muted, true);
            continue;
        }
        const auto &e = b.top[i];
        const Rgba tone = e.isDir ? folderTones[i % std::size(folderTones)] : kindColorOf(P, e.kind);
        fill(ui_, bx, 8.f, fade(tone, e.isDir ? 0.20f : 0.42f));
        const std::string id = pre + "page/map/" + std::to_string(i);
        if (live) {
            stateLayer(ui_, id, bx, 8.f, P.colorOnSurface, {.zoomHover = false});
            ui_.tip(id, e.name + (e.isDir ? "/" : "") + " · " + FsModel::formatSize(int64_t(e.bytes), false) + " · " + pct(e.bytes));
        }
        // Inside a folder big enough: its own largest, under its name
        const std::vector<survey::Entry> *kids = nullptr;
        if (e.isDir)
            for (const auto &in : b.inside) if (in.first == e.path) { kids = &in.second; break; }
        if (kids && bx.w >= 150.f && bx.h >= 100.f) {
            boxLabel(bx, e.name + "  " + FsModel::formatSize(int64_t(e.bytes), false), e.bytes, type::labelLarge, P.colorOnSurface, false);
            std::vector<double> ks;
            uint64_t kidSum = 0;
            for (const auto &k : *kids) { ks.push_back(double(k.bytes)); kidSum += k.bytes; }
            if (e.bytes > kidSum) ks.push_back(double(e.bytes - kidSum));  // the rest of it: left empty
            const Box in{bx.x + 4.f, bx.y + 26.f, bx.w - 8.f, bx.h - 30.f};
            const auto kb = squarify(ks, in);
            for (size_t j = 0; j < kids->size() && j < kb.size(); ++j) {
                const auto &k = (*kids)[j];
                const Box kx{kb[j].x + 1.f, kb[j].y + 1.f, kb[j].w - 2.f, kb[j].h - 2.f};
                if (kx.w <= 1.f || kx.h <= 1.f) continue;
                fill(ui_, kx, 6.f, fade(k.isDir ? tone : kindColorOf(P, k.kind), k.isDir ? 0.30f : 0.50f));
                const std::string kid = id + "/" + std::to_string(j);
                if (live) {
                    stateLayer(ui_, kid, kx, 6.f, P.colorOnSurface, {.zoomHover = false});
                    ui_.tip(kid, e.name + "/" + k.name + " · " + FsModel::formatSize(int64_t(k.bytes), false) + " · " + pct(k.bytes));
                }
                boxLabel(kx, k.name, k.bytes, type::bodySmall, P.colorOnSurface, true);
            }
        } else {
            boxLabel(bx, e.name, e.bytes, type::labelLarge, P.colorOnSurface, true);
        }
    }

    // The largest files, at any level
    if (nf) {
        float fy = map.bottom() + 20.f;
        text(ui_, "Largest files, at any level", card.x + cp, fy + 14.f, type::labelLarge, P.colorOnSurface);
        fy += 24.f;
        const float colW = two ? (inner - 24.f) / 2.f : inner;
        for (size_t k = 0; k < nf; ++k) {
            const auto &e = b.files[k];
            const size_t col = two ? k / fileRows : 0, row = two ? k % fileRows : k;
            const float rx = card.x + cp + float(col) * (colW + 24.f), ry = fy + float(row) * rowH;
            const Box rb{rx - 6.f, ry, colW + 12.f, rowH};
            const std::string id = pre + "page/bigfile/" + std::to_string(k);
            if (live) {
                stateLayer(ui_, id, rb, 8.f, P.colorOnSurface, {.zoomHover = false});
                ui_.tip(id, e.note);
            }
            const std::string sz = FsModel::formatSize(int64_t(e.bytes), false);
            const float szW = textWidth(ui_, sz, type::bodyMedium);
            text(ui_, sz, rx + colW, ry + 19.f, type::bodyMedium, muted, Align::Right);
            fill(ui_, {rx, ry + 9.f, 4.f, 12.f}, 2.f, kindColorOf(P, e.kind));
            // its folder dimmed, its name plain
            const size_t sl = e.note.rfind('/');
            const std::string folder = sl == std::string::npos ? "" : e.note.substr(0, sl + 1);
            const float avail = colW - szW - 22.f;
            const float nameW = std::min(avail, textWidth(ui_, e.name, type::bodyMedium));
            const float folderW = std::max(0.f, avail - nameW);
            float tx = rx + 12.f;
            if (!folder.empty() && folderW > 30.f) {
                const std::string fe = elided(ui_, folder, type::bodyMedium, folderW);
                text(ui_, fe, tx, ry + 19.f, type::bodyMedium, muted);
                tx += textWidth(ui_, fe, type::bodyMedium);
            }
            text(ui_, elided(ui_, e.name, type::bodyMedium, nameW + 1.f), tx, ry + 19.f, type::bodyMedium, P.colorOnSurface);
        }
    }
    return card.bottom();
}

// An unsorted folder: its loose files into a folder each, by kind or by date
float App::drawTidyCard(const survey::Tidy &t, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const std::string pre = live ? "" : "peek/";
    const float cp = 20.f, inner = w - cp * 2.f, rowH = 50.f;
    const bool byDate = page_.tidyByDate;
    const auto &plan = byDate ? t.byDate : t.byKind;
    const size_t shown = std::min<size_t>(plan.size(), 8);
    size_t moving = 0;
    for (const auto &m : plan) moving += m.names.size();
    const size_t staying = t.loose - moving;
    float h = cp + 30.f + 8.f + 32.f + 12.f + float(shown) * rowH + (plan.size() > shown ? 26.f : 0.f) + 12.f + 40.f + cp - 4.f;
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, "Tidy up", card.x + cp, card.y + cp + 14.f, type::titleMedium, P.colorOnSurface);
    text(ui_, counted(t.loose, "loose file", "loose files") + " here", card.right() - cp, card.y + cp + 14.f, type::bodySmall, muted, Align::Right);
    float cy = card.y + cp + 30.f + 8.f;
    // By kind | By date
    {
        float px = card.x + cp;
        for (int k = 0; k < 2; ++k) {
            const bool on = (k == 1) == byDate;
            PillSpec ps{.text = k ? "By date" : "By kind", .icon = k ? "calendar_month" : "category",
                        .variant = on ? PillVariant::Filled : PillVariant::Tonal, .compact = true, .enabled = live};
            pillButton(ui_, pre + (k ? "page/tidy/date" : "page/tidy/kind"), px, cy, ps);
            px += pillWidth(ui_, ps) + 8.f;
        }
        const std::string what = byDate ? "A folder for each month they were last changed in (each year, over a longer span)"
                                        : "A folder for each kind; one that is there already takes its kind";
        text(ui_, elided(ui_, what, type::bodySmall, card.right() - cp - px - 8.f), px + 8.f, cy + 21.f, type::bodySmall, muted);
    }
    cy += 32.f + 12.f;
    for (size_t i = 0; i < shown; ++i) {
        const auto &m = plan[i];
        fill(ui_, {card.x + cp, cy, inner, 1.f}, 0, fade(P.outlineVariant, 0.5f));
        const Box ib{card.x + cp, cy + (rowH - 32.f) / 2.f, 32.f, 32.f};
        fill(ui_, ib, 9.f, m.exists ? fade(P.primary, 0.14f) : fade(P.chartSeries[2], 0.18f));
        glyph(ui_, m.exists ? "folder" : "create_new_folder", ib.cx(), ib.cy(), 18, m.exists ? P.primary : P.colorOnSurface);
        const std::string right = counted(m.names.size(), "file", "files") + " · " + FsModel::formatSize(int64_t(m.bytes), false);
        const float rw = textWidth(ui_, right, type::bodyMedium);
        text(ui_, right, card.x + cp + inner, cy + rowH / 2.f + 5.f, type::bodyMedium, P.colorOnSurface, Align::Right);
        const float tx = ib.right() + 14.f, tw = card.x + cp + inner - rw - 20.f - tx;
        const std::string title = m.folder + "/" + (m.exists ? "" : "  (new)");
        text(ui_, elided(ui_, title, type::titleSmall, tw), tx, cy + rowH / 2.f - 3.f, type::titleSmall, P.colorOnSurface);
        std::string sample;
        for (size_t k = 0; k < m.names.size() && k < 4; ++k) sample += (k ? ", " : "") + m.names[k];
        if (m.names.size() > 4) sample += ", and " + std::to_string(m.names.size() - 4) + " more";
        text(ui_, elided(ui_, sample, type::bodySmall, tw), tx, cy + rowH / 2.f + 14.f, type::bodySmall, muted);
        cy += rowH;
    }
    if (plan.size() > shown) {
        size_t more = 0;
        for (size_t i = shown; i < plan.size(); ++i) more += plan[i].names.size();
        text(ui_, "and " + counted(plan.size() - shown, "folder", "folders") + " more, " + counted(more, "file", "files"), card.x + cp + 46.f,
             cy + 18.f, type::bodySmall, muted);
        cy += 26.f;
    }
    fill(ui_, {card.x + cp, cy, inner, 1.f}, 0, fade(P.outlineVariant, 0.5f));
    cy += 12.f;
    const PillSpec go{.text = "Move " + counted(moving, "file", "files") + " into " + counted(plan.size(), "folder", "folders"),
                      .icon = "auto_fix_high", .variant = PillVariant::Filled, .compact = true, .enabled = live && moving > 0};
    const float gw = pillWidth(ui_, go);
    pillButton(ui_, pre + "page/tidy/go", card.x + cp + inner - gw, cy + 4.f, go);
    std::string foot = staying ? (staying == 1 ? std::string("1 file stays where it is") : thousands(staying) + " files stay where they are") + " (no folder for their kind). " : std::string();
    foot += "Undo puts everything back.";
    text(ui_, elided(ui_, foot, type::bodySmall, inner - gw - 16.f), card.x + cp, cy + 24.f, type::bodySmall, muted);
    return card.bottom();
}

void App::pageTidy(const std::string &dir) {
    std::vector<std::pair<std::string, std::string>> moves;
    size_t folders = 0;
    if (page_.survey) {
        std::lock_guard lk(page_.survey->mu);
        const auto &t = page_.survey->res.tidy;
        const auto &plan = page_.tidyByDate ? t.byDate : t.byKind;
        folders = plan.size();
        for (const auto &m : plan)
            for (const auto &n : m.names) moves.emplace_back(dir + "/" + n, m.folder);
    }
    if (moves.empty()) return;
    ops::UndoStep step;
    const std::string err = ops::tidy(dir, moves, &step);
    if (!step.moves.empty()) {
        const size_t n = step.moves.size();
        undo_.push_back(std::move(step));
        if (undo_.size() > 50) undo_.erase(undo_.begin());
        toastInfo("Moved " + counted(n, "file", "files") + " into " + counted(folders, "folder", "folders"), "undo", "Undo");
    }
    if (!err.empty()) toastError(err);
    fsModel_.refresh();
    if (page_.survey) {  // off the card at once; the walk that follows the change reads it anew
        std::lock_guard lk(page_.survey->mu);
        page_.survey->res.tidy = {};
    }
    dirty_ = true;
}

float App::drawFolderPage(const FileItem *f, int idx, kit::Box area, float scroll, bool live, bool front) {
    const auto &P = ui_.pal();
    const std::string pre = live ? "" : "peek/";
    const float pad = area.w < 640.f ? 20.f : 36.f;
    const float colW = std::min(kFolderColW, area.w - pad * 2.f);
    const float colX = area.x + (area.w - colW) * 0.5f;
    float y = area.y + 24.f - scroll;
    const bool real = !f->path.empty() && f->path[0] == '/' && !inTrashView() && !inArchive();

    survey::Result sv;
    bool svHave = false;
    ItemPage::Peek peek;
    if (front) {
        if (real) requestSurvey(*f);
        if (page_.survey) {
            std::lock_guard lk(page_.survey->mu);
            if (page_.survey->key.compare(0, f->path.size() + 1, f->path + "\n") == 0) {
                sv = page_.survey->res;
                svHave = page_.survey->have;
            }
        }
        std::lock_guard lk(page_.peek->mu);
        peek = page_.peek->peek;
    }
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;

    // ── Header: the icon (its Look), what it is, its numbers, its actions ──
    const Box tile{colX, y, kIconTile, kIconTile};
    fill(ui_, tile, 22.f, cardFill);
    if (live && real) {
        stateLayer(ui_, "page/look", tile, 22.f, P.colorOnSurface, {.zoomHover = true});
        ui_.tip("page/look", "Colour and symbol");
    }
    kit::icon(ui_, f->icon, tile.cx(), tile.cy(), 60.f);

    const float ix = tile.right() + 20.f;
    const float iw = std::max(120.f, colX + colW - ix);
    float iy = y;
    project::Info pi;
    if (front && real) {
        requestProject(f->path, false);
        if (page_.project) {
            std::lock_guard lk(page_.project->mu);
            if (page_.project->path == f->path) pi = page_.project->info;
        }
    }
    wineprefix::Info wi;
    if (front && real) {
        requestWine(f->path);
        if (page_.wine) {
            std::lock_guard lk(page_.wine->mu);
            if (page_.wine->path == f->path) wi = page_.wine->info;
        }
    }
    std::string kindLabel = "FOLDER";
    if (sv.downloadsLike) kindLabel += "  ·  DOWNLOADS";
    if (sv.media.like) kindLabel += sv.media.videos == 0 ? "  ·  PHOTOS" : sv.media.photos == 0 ? "  ·  VIDEOS" : "  ·  PHOTOS & VIDEOS";
    if (wi.prefix) kindLabel += wi.proton ? "  ·  PROTON PREFIX" : "  ·  WINE PREFIX";
    if (sv.big.like) kindLabel += "  ·  VERY LARGE";
    const bool tidy = sv.tidy.like && !pi.isProject() && !wi.prefix && (!sv.tidy.byKind.empty() || !sv.tidy.byDate.empty());
    if (tidy) kindLabel += "  ·  UNSORTED";
    for (size_t k = 0; k < pi.kinds.size() && k < 3; ++k) {
        std::string up = pi.kinds[k];
        for (auto &c : up) c = char(std::toupper(static_cast<unsigned char>(c)));
        kindLabel += "  ·  " + up;
    }
    text(ui_, elided(ui_, kindLabel, type::labelLarge, iw), ix, iy + 14.f, type::labelLarge, P.primary);
    iy += 22.f;
    {
        text(ui_, elided(ui_, f->label(), type::headlineMedium, iw), ix, iy + 30.f, type::headlineMedium, P.colorOnSurface);
        iy += 40.f;
    }
    {
        std::string sub = FsModel::collapseHome(std::filesystem::path(f->path).parent_path().string());
        if (svHave) {
            sub += "  ·  " + FsModel::formatSize(int64_t(sv.total), false) + (sv.done ? (sv.truncated || sv.shallow ? "+" : "") : "…");
            sub += "  ·  " + itemsText(sv.topLevel);
        }
        if (!f->modified.empty()) sub += "  ·  " + f->modified;
        text(ui_, elided(ui_, sub, type::bodyLarge, iw), ix, iy + 18.f, type::bodyLarge, muted);
        iy += 28.f;
    }
    // The facts that take a stat: a line of them, and the ones that may be long on their own
    if (real || f->isLink) {
        const Details::Info info = front ? details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes) : Details::Info{};
        std::string line;
        if (!info.created.empty()) line += "Created " + info.created;
        if (!info.owner.empty()) line += (line.empty() ? "" : "  ·  ") + std::string("Owner ") + info.owner;
        if (f->isLink && !info.linkTarget.empty()) line += (line.empty() ? "" : "  ·  ") + std::string("Points to ") + info.linkTarget + (info.linkBroken ? " (missing)" : "");
        if (!line.empty()) {
            text(ui_, elided(ui_, line, type::bodySmall, iw), ix, iy + 14.f, type::bodySmall, fade(muted, 0.85f));
            iy += 20.f;
        }
        if (!info.comment.empty()) {
            text(ui_, elided(ui_, "“" + info.comment + "”", type::bodyMedium, iw), ix, iy + 16.f, type::bodyMedium, P.colorOnSurface);
            iy += 22.f;
        }
    }
    iy = pageActions(f, idx, false, live, front, false, ix, iy + 10.f, iw, area, true);
    y = std::max(tile.bottom(), iy) + 24.f;

    auto kindColor = [&](int k) { return kindColorOf(P, k); };
    auto cardTitle = [&](const std::string &t, float cx, float cy, float cw, const std::string &right, Rgba rightColor) {
        text(ui_, t, cx, cy + 18.f, type::titleMedium, P.colorOnSurface);
        if (!right.empty())
            text(ui_, elided(ui_, right, type::bodySmall, cw * 0.6f), cx + cw, cy + 18.f, type::bodySmall, rightColor, Align::Right);
    };

    // ── Project / Git & Wine prefix cards (lazy WASM plugin first, built-in fallback) ──
    bool folderPluginFallback = false;
    std::optional<InspectorDoc> folderPluginDoc;
    if (front && real && folderCardsWasm_.available()) {
        folderPluginDoc = folderCardsWasm_.inspectorFor(f->path, &folderPluginFallback);
        if (!folderPluginDoc && !folderPluginFallback) folderCardsWasm_.inspect(f->path);
    }
    if (folderPluginDoc && !folderPluginDoc->cards.empty()) {
        y = drawInspectorCards(*folderPluginDoc, colX, y, colW, live);
    } else {
        // ── A project: its git and what runs it ──
        if (real && pi.isProject()) y = drawProjectCards(pi, colX, y, colW, live) + 16.f;
        // ── A Wine prefix: its Windows and programs ──
        if (real && wi.prefix) y = drawWineCard(f->path, wi, colX, y, colW, live) + 16.f;
    }
    // ── Photos: the newest, when, by what ──
    if (real && sv.media.like) y = drawPhotoCard(sv.media, colX, y, colW, live, front) + 16.f;
    // ── Unsorted: where its loose files would go ──
    if (real && tidy) y = drawTidyCard(sv.tidy, colX, y, colW, live) + 16.f;
    // ── Very large: where the space goes ──
    if (real && sv.big.like && !sv.big.top.empty()) y = drawBigCard(sv.big, sv.total, colX, y, colW, live) + 16.f;

    // ── What's in it ──
    if (real && svHave && sv.total > 0) {
        const float cp = 20.f;
        const float inner = colW - cp * 2.f;
        // The legend first, to know the card's height
        struct Leg { int k; std::string s; float w; };
        std::vector<Leg> legs;
        std::vector<int> order;
        for (int k = 0; k < survey::kKinds; ++k)
            if (sv.byKind[k] > 0) order.push_back(k);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            if ((a == survey::Other) != (b == survey::Other)) return b == survey::Other;  // Other last
            return sv.byKind[a] > sv.byKind[b];
        });
        for (int k : order) {
            const std::string s = std::string(survey::kindName(k)) + "  " + FsModel::formatSize(int64_t(sv.byKind[k]), false);
            legs.push_back({k, s, 16.f + textWidth(ui_, s, type::bodyMedium) + 22.f});
        }
        int legRows = 1;
        {
            float lx = 0.f;
            for (const auto &l : legs) {
                if (lx > 0.f && lx + l.w > inner) { ++legRows; lx = 0.f; }
                lx += l.w;
            }
        }
        const float h = cp + 26.f + 12.f + 14.f + 14.f + float(legRows) * 22.f + cp - 6.f;
        const Box card{colX, y, colW, h};
        fill(ui_, card, 20.f, cardFill);
        std::string right = sv.done ? (sv.shallow ? "top level only (a slow drive)" : sv.truncated ? "at least: too many files to count all" : "by size")
                                    : "counting…";
        cardTitle("What's in it", card.x + cp, card.y + cp - 4.f, inner, right, muted);
        float by = card.y + cp + 26.f + 8.f;
        // The bar: each kind's share, 2 px apart; a sliver still shows
        {
            const float gap = 2.f;
            const float avail = inner - gap * float(std::max<size_t>(1, order.size()) - 1);
            float bx = card.x + cp;
            SkCanvas *c = ui_.canvas();
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(bx, by, inner, 14.f), 7.f, 7.f), true);
            for (size_t i = 0; i < order.size(); ++i) {
                const float share = float(double(sv.byKind[order[i]]) / double(sv.total));
                const float w = i + 1 == order.size() ? card.x + cp + inner - bx : std::max(3.f, std::round(avail * share));
                fill(ui_, {bx, by, std::max(0.f, w), 14.f}, 0, kindColor(order[i]));
                bx += w + gap;
            }
            c->restore();
        }
        by += 14.f + 14.f;
        float lx = card.x + cp;
        for (const auto &l : legs) {
            if (lx > card.x + cp && lx + l.w > card.x + cp + inner) { lx = card.x + cp; by += 22.f; }
            fill(ui_, {lx, by + 4.f, 10.f, 10.f}, 3.f, kindColor(l.k));
            text(ui_, l.s, lx + 16.f, by + 13.f, type::bodyMedium, P.colorOnSurface);
            lx += l.w;
        }
        y = card.bottom() + 16.f;
    }

    // ── Clean up (a downloads folder) ──
    if (real && !sv.cleanup.empty()) {
        const float cp = 20.f, rowH = 58.f, fileH = 32.f;
        const float inner = colW - cp * 2.f;
        float h = cp + 30.f;
        for (const auto &g : sv.cleanup) {
            h += rowH;
            if (front && page_.cleanOpen == g.id) h += 12.f + float(std::min(g.items.size(), kCleanListMax)) * fileH + (g.items.size() > kCleanListMax ? fileH : 0.f) + 12.f;
        }
        h += 34.f + cp - 8.f;
        const Box card{colX, y, colW, h};
        fill(ui_, card, 20.f, cardFill);
        cardTitle("Clean up", card.x + cp, card.y + cp - 4.f, inner,
                  FsModel::formatSize(int64_t(sv.cleanupBytes), false) + " could go" + (sv.done ? "" : " · checking again…"), P.warningOrange);
        float ry = card.y + cp + 30.f;
        for (const auto &g : sv.cleanup) {
            const bool open = front && page_.cleanOpen == g.id;
            fill(ui_, {card.x + cp, ry, inner, 1.f}, 0, fade(P.outlineVariant, 0.5f));
            // count badge, title and why, size, Review, Move to trash
            const Box badge{card.x + cp, ry + (rowH - 34.f) / 2.f, 34.f, 34.f};
            fill(ui_, badge, 10.f, fade(P.warningOrange, 0.16f));
            text(ui_, std::to_string(g.items.size()), badge.cx(), midBaseline(ui_, type::labelLarge, badge.y, badge.h), type::labelLarge, P.warningOrange,
                 Align::Center);
            // Buttons from the right
            float bx = card.x + cp + inner;
            const PillSpec trash{.text = "Move to trash", .icon = "delete", .variant = PillVariant::Tonal, .destructive = true, .compact = true,
                                 .enabled = live};
            bx -= pillWidth(ui_, trash);
            pillButton(ui_, pre + "page/clean/trash/" + g.id, bx, ry + (rowH - 32.f) / 2.f, trash);
            const PillSpec review{.text = open ? "Hide" : "Review", .icon = open ? "expand_less" : "expand_more", .variant = PillVariant::Tonal,
                                  .compact = true, .enabled = live};
            bx -= pillWidth(ui_, review) + 8.f;
            pillButton(ui_, pre + "page/clean/review/" + g.id, bx, ry + (rowH - 32.f) / 2.f, review);
            const std::string size = FsModel::formatSize(int64_t(g.bytes), false);
            bx -= 16.f;
            text(ui_, size, bx, midBaseline(ui_, type::labelLarge, ry, rowH), type::labelLarge, P.colorOnSurface, Align::Right);
            bx -= textWidth(ui_, size, type::labelLarge) + 16.f;
            const float tx = badge.right() + 14.f;
            const float tw = std::max(40.f, bx - tx);
            text(ui_, elided(ui_, g.title, type::titleSmall, tw), tx, ry + rowH / 2.f - 3.f, type::titleSmall, P.colorOnSurface);
            text(ui_, elided(ui_, g.why, type::bodySmall, tw), tx, ry + rowH / 2.f + 15.f, type::bodySmall, muted);
            ry += rowH;
            if (open) {
                // Its files, ticked: the unticked stay when it's moved to the trash
                const float lx = tx, lw = card.x + cp + inner - tx;
                const Box list{lx, ry, lw, float(std::min(g.items.size(), kCleanListMax)) * fileH + (g.items.size() > kCleanListMax ? fileH : 0.f) + 12.f};
                fill(ui_, list, 12.f, P.windowBody);
                float fy = ry + 6.f;
                for (size_t k = 0; k < g.items.size() && k < kCleanListMax; ++k) {
                    const auto &en = g.items[k];
                    const Box rb{lx + 4.f, fy, lw - 8.f, fileH};
                    const std::string id = pre + "page/clean/tick/" + g.id + "/" + std::to_string(k);
                    if (live) stateLayer(ui_, id, rb, 8.f, P.colorOnSurface, {.zoomHover = false});
                    const bool on = !page_.cleanSkip.count(en.path);
                    const Box ind{rb.x + 10.f, rb.cy() - 9.f, 18.f, 18.f};
                    if (on) {
                        fill(ui_, ind, 4.f, P.primary);
                        glyph(ui_, "check", ind.cx(), ind.cy(), 14, P.colorOnPrimary);
                    } else {
                        stroke(ui_, ind, 4.f, 2.f, fade(muted, 0.7f));
                    }
                    const std::string sz = FsModel::formatSize(int64_t(en.bytes), false);
                    const float szX = rb.right() - 10.f;
                    text(ui_, sz, szX, midBaseline(ui_, type::bodyMedium, rb.y, rb.h), type::bodyMedium, P.colorOnSurface, Align::Right);
                    const float noteW = std::min(220.f, textWidth(ui_, en.note, type::bodySmall));
                    const float noteX = szX - 70.f - noteW;
                    text(ui_, elided(ui_, en.note, type::bodySmall, noteW + 1.f), noteX, midBaseline(ui_, type::bodySmall, rb.y, rb.h), type::bodySmall, muted);
                    const float nx = ind.right() + 12.f;
                    text(ui_, elided(ui_, en.name, type::bodyMedium, std::max(20.f, noteX - nx - 12.f)), nx, midBaseline(ui_, type::bodyMedium, rb.y, rb.h),
                         type::bodyMedium, on ? P.colorOnSurface : muted);
                    fy += fileH;
                }
                if (g.items.size() > kCleanListMax)
                    text(ui_, "and " + std::to_string(g.items.size() - kCleanListMax) + " more (they go too unless unticked)", lx + 42.f,
                         midBaseline(ui_, type::bodySmall, fy, fileH), type::bodySmall, muted);
                ry += list.h + 12.f;
            }
        }
        fill(ui_, {card.x + cp, ry, inner, 1.f}, 0, fade(P.outlineVariant, 0.5f));
        text(ui_, elided(ui_, "They go to the trash: Undo, or the trash itself, brings them back.", type::bodySmall, inner), card.x + cp, ry + 24.f,
             type::bodySmall, muted);
        y = card.bottom() + 16.f;
    }

    // ── Largest and Recent: side by side when there's room ──
    if (!sv.largest.empty() && sv.largest[0].bytes == 0) sv.largest.clear();  // nothing has a size: no ranking
    if (sv.big.like && !sv.big.top.empty()) sv.largest.clear();                // the size map says it better
    if (real && svHave && (!sv.largest.empty() || !sv.recent.empty())) {
        const bool two = colW >= 720.f && !sv.largest.empty() && !sv.recent.empty();  // one alone: the whole width
        const float cw = two ? (colW - 16.f) / 2.f : colW;
        const float cp = 20.f;
        const float bigRow = 40.f, newRow = 40.f;
        const float hBig = cp + 34.f + float(sv.largest.size()) * bigRow + cp - 6.f;
        const float hNew = cp + 34.f + float(sv.recent.size()) * newRow + cp - 6.f;
        const float h = two ? std::max(hBig, hNew) : 0.f;
        const Box bigCard{colX, y, cw, two ? h : hBig};
        const Box newCard{two ? colX + cw + 16.f : colX, two || sv.largest.empty() ? y : bigCard.bottom() + 16.f, cw, two ? h : hNew};
        if (!sv.largest.empty()) {
            fill(ui_, bigCard, 20.f, cardFill);
            cardTitle("Largest", bigCard.x + cp, bigCard.y + cp - 4.f, cw - cp * 2.f, sv.done ? "" : "counting…", muted);
            float ry = bigCard.y + cp + 34.f;
            const double top = double(std::max<uint64_t>(1, sv.largest[0].bytes));
            for (size_t k = 0; k < sv.largest.size(); ++k) {
                const auto &en = sv.largest[k];
                const Box rb{bigCard.x + cp - 8.f, ry - 4.f, cw - cp * 2.f + 16.f, bigRow};
                if (live) stateLayer(ui_, "page/big/" + std::to_string(k), rb, 10.f, P.colorOnSurface, {.zoomHover = false});
                const std::string sz = FsModel::formatSize(int64_t(en.bytes), false);
                const float right = bigCard.x + cw - cp;
                text(ui_, sz, right, ry + 14.f, type::bodyMedium, muted, Align::Right);
                const float nameW = right - (bigCard.x + cp) - textWidth(ui_, sz, type::bodyMedium) - 12.f;
                glyph(ui_, en.isDir ? "folder" : "draft", bigCard.x + cp + 8.f, ry + 9.f, 16, muted);
                text(ui_, elided(ui_, en.name, type::bodyMedium, nameW - 22.f), bigCard.x + cp + 22.f, ry + 14.f, type::bodyMedium, P.colorOnSurface);
                const float bw = cw - cp * 2.f;
                fill(ui_, {bigCard.x + cp, ry + 22.f, bw, 5.f}, 2.5f, fade(P.colorOnSurface, 0.07f));
                fill(ui_, {bigCard.x + cp, ry + 22.f, std::max(5.f, float(double(bw) * double(en.bytes) / top)), 5.f}, 2.5f,
                     en.isDir ? P.primary : kindColor(en.kind));
                ry += bigRow;
            }
        }
        if (!sv.recent.empty()) {
            fill(ui_, newCard, 20.f, cardFill);
            cardTitle("Recent", newCard.x + cp, newCard.y + cp - 4.f, cw - cp * 2.f, "", muted);
            float ry = newCard.y + cp + 34.f;
            const int64_t now = int64_t(std::time(nullptr));
            for (size_t k = 0; k < sv.recent.size(); ++k) {
                const auto &en = sv.recent[k];
                const Box rb{newCard.x + cp - 8.f, ry - 4.f, cw - cp * 2.f + 16.f, newRow};
                if (live) stateLayer(ui_, "page/new/" + std::to_string(k), rb, 10.f, P.colorOnSurface, {.zoomHover = false});
                kit::icon(ui_, FsModel::detectKindAndIcon(en.name, en.isDir, false, false).second, newCard.x + cp + 14.f, ry + 16.f, 28.f);
                const std::string when = survey::ago(en.mtime, now);
                const float right = newCard.x + cw - cp;
                text(ui_, when, right, ry + 21.f, type::bodyMedium, muted, Align::Right);
                const float nameW = right - (newCard.x + cp + 38.f) - textWidth(ui_, when, type::bodyMedium) - 12.f;
                text(ui_, elided(ui_, en.name, type::bodyMedium, nameW), newCard.x + cp + 38.f, ry + 21.f, type::bodyMedium, P.colorOnSurface);
                ry += newRow;
            }
        }
        y = std::max(sv.largest.empty() ? y : bigCard.bottom(), sv.recent.empty() ? y : newCard.bottom()) + 24.f;
    }

    // ── Owner and permissions (page_perms.cpp) ──
    if (front && (real || f->isLink)) {
        const Details::Info di = details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes);
        const float h = pagePermsCard(f->path, di, colX, y, std::min(colW, 560.f), live, live && pageHasTerminal(*f));
        if (h > 0.f) y += h + 24.f;
    }

    // ── Inside: its first entries, small; each opens its own page ──
    if (front && peek.ready) {
        text(ui_, peek.entries.empty() ? "Empty folder" : "Inside", colX, y + 18.f, type::titleMedium, P.colorOnSurface);
        const size_t rest = peek.entries.size() + peek.more;
        y += 34.f;
        const float tw = 96.f, th = 84.f;
        const int cols = std::max(1, int((colW + 6.f) / (tw + 6.f)));
        const int maxShown = cols * 2;
        const int shown = std::min<int>(int(peek.entries.size()), maxShown);
        for (int k = 0; k < shown; ++k) {
            const auto &en = peek.entries[size_t(k)];
            const Box tb{colX + float(k % cols) * (tw + 6.f), y + float(k / cols) * (th + 6.f), tw, th};
            stateLayer(ui_, pre + "page/child/" + std::to_string(k), tb, 12.f, P.colorOnSurface, {.zoomHover = true});
            kit::icon(ui_, en.icon, tb.cx(), tb.y + 30.f, 36.f);
            label(ui_, en.name, {tb.x + 6.f, tb.y + 54.f, tb.w - 12.f, 22.f}, type::bodySmall, P.colorOnSurface, Align::Center);
        }
        if (shown > 0) y += float((shown + cols - 1) / cols) * (th + 6.f);
        if (rest > size_t(shown)) {
            y += 4.f;
            pillButton(ui_, pre + "page/opendir", colX, y,
                       {.text = "Open the folder · " + std::to_string(rest - size_t(shown)) + " more", .icon = "folder_open",
                        .variant = PillVariant::Text, .compact = true});
            y += 40.f;
        }
        y += 12.f;
    }
    const float bottom = y;

    // ── The Look popover, over everything, under the icon ──
    if (live && real && page_.lookOpen) {
        const kit::FolderLook look = kit::folderLook(f->icon);
        const float pw = std::min(colW, 452.f), pp = 16.f;
        const float cell = 44.f;
        const int perRow = std::max(1, int((pw - pp * 2.f + 6.f) / (cell + 6.f)));
        const int nSym = int(kit::folderSymbols().size()) + 1;
        const float ph = pp + 22.f + 8.f + 34.f + 16.f + float((nSym + perRow - 1) / perRow) * (cell + 6.f) + pp - 6.f;
        const Box card{tile.x, tile.bottom() + 8.f, pw, ph};
        fill(ui_, card.inset(-1.f).moved(0.f, 2.f), 19.f, fade(P.scrim, 0.10f));  // a soft lift off the cards under it
        fill(ui_, card, 18.f, P.surfaceContainerHighest);
        ui_.hit("page/look/card", card, 18.f, kClick | kNoHover);
        text(ui_, "Look", card.x + pp, card.y + pp + 14.f, type::titleSmall, P.colorOnSurface);
        float sx = card.x + pp, sy = card.y + pp + 30.f;
        auto swatch = [&](const std::string &id, std::optional<Rgba> c, const std::string &tip) {
            const Box sb{sx, sy, 34.f, 34.f};
            const std::string hid = "page/color/" + (id.empty() ? std::string("none") : id);
            ui_.hit(hid, sb, 17.f);
            ui_.tip(hid, tip);
            const float r = 13.f + (ui_.hovered(hid) ? 1.5f : 0.f);
            if (c) circle(ui_, sb.cx(), sb.cy(), r, *c);
            else {
                circle(ui_, sb.cx(), sb.cy(), r, P.surfaceContainerHigh);
                glyph(ui_, "format_color_reset", sb.cx(), sb.cy(), 16, muted);
            }
            if (look.color == id) {
                SkPaint ring;
                ring.setAntiAlias(true);
                ring.setStyle(SkPaint::kStroke_Style);
                ring.setStrokeWidth(2.5f);
                ring.setColor4f({P.colorOnSurface.r, P.colorOnSurface.g, P.colorOnSurface.b, P.colorOnSurface.a});
                ui_.canvas()->drawCircle(sb.cx(), sb.cy(), 17.f, ring);
            }
            sx += 42.f;
        };
        swatch("", std::nullopt, "No colour");
        for (const auto &c : kit::folderColors()) {
            if (sx + 34.f > card.right() - pp) { sx = card.x + pp; sy += 42.f; }
            swatch(c.id, c.rgb, c.label);
        }
        sy += 34.f + 16.f;
        int i = 0;
        auto symbolCell = [&](const std::string &glyphName, const std::string &tip) {
            const Box cb{card.x + pp + float(i % perRow) * (cell + 6.f), sy + float(i / perRow) * (cell + 6.f), cell, cell};
            const std::string id = "page/symbol/" + (glyphName.empty() ? std::string("none") : glyphName);
            const bool on = look.symbol == glyphName;
            if (on) fill(ui_, cb, 12.f, P.secondaryContainer);
            stateLayer(ui_, id, cb, 12.f, P.colorOnSurface, {.zoomHover = true});
            ui_.tip(id, tip);
            if (glyphName.empty()) kit::icon(ui_, kit::folderIconName(look.base, look.color, ""), cb.cx(), cb.cy(), 30.f);
            else glyph(ui_, glyphName, cb.cx(), cb.cy(), 22, on ? P.colorOnSecondaryContainer : muted);
            ++i;
        };
        symbolCell("", "Its own");
        for (const auto &s : kit::folderSymbols()) symbolCell(s.glyph, s.label);
    }
    return bottom;
}

}  // namespace files
