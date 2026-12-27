// File stacks in the window (stacks.hpp is the store): the status bar's stacks button is the menu
// of stacks, a stack opens as a page of its own (the folder view of its files, stack://<slug>)
// with its toolbar above the files: its name (the menu again, to switch), its address, Remove
// for the selection, Paste (adds the copied files), Rename, Copy address and Remove the stack.
// Files go in from any folder: the item's menu (Add to stack…), the stacks menu (the selection),
// a drop on the page or on the stacks button, or a paste on the page.
//
// An app's stack (stacks.wit) is read-only here: its page shows the app's files (in its storage)
// with the app's mark, Open in the app and Copy address; files added to it are offered to the
// app (stillwater-app ... --offer), which answers for each: taken in, or turned down and why.
#include "app.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <unordered_set>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;

namespace {
std::string itemsText(size_t n) { return n == 1 ? std::string("1 item") : std::to_string(n) + " items"; }

// Paths other programs can open: not virtual ones, nor an app's storage (/proc/self/fd/<n>: this
// process's own descriptor)
std::vector<std::string> onDisk(std::vector<std::string> paths) {
    std::erase_if(paths, [](const std::string &p) { return p.empty() || p[0] != '/' || p.rfind("/proc/", 0) == 0; });
    return paths;
}

std::string baseOf(const std::string &p) { return p.substr(p.rfind('/') + 1); }

// "pictures", "PDF files": what an app's stack takes, for a toast
std::string takesText(const StackStore::Stack &st) {
    if (st.accepts.size() == 1) {
        const std::string &a = st.accepts.front();
        if (a == "image/*") return "pictures";
        if (a == "video/*") return "videos";
        if (a == "audio/*") return "audio files";
        if (a == "text/*") return "text files";
    }
    return "some kinds of files";
}

// Where a copy for another app goes: a folder of its own. What is in an app's encrypted storage is
// kept in memory ($XDG_RUNTIME_DIR), unless it is too big for that; the rest on the disk.
std::string editFolder(const std::string &pkg, bool secret, uint64_t bytes) {
    namespace fs = std::filesystem;
    const char *rt = std::getenv("XDG_RUNTIME_DIR"), *cache = std::getenv("XDG_CACHE_HOME"), *home = std::getenv("HOME");
    std::string base;
    struct statvfs v{};
    if (secret && rt && *rt == '/' && ::statvfs(rt, &v) == 0 && uint64_t(v.f_bavail) * v.f_frsize / 2 >= bytes) base = rt;
    else base = cache && *cache == '/' ? std::string(cache) : std::string(home ? home : "/tmp") + "/.cache";
    std::random_device rd;
    std::string dir = base + "/stillwater/stack-edits/" + pkg + "/" + std::to_string((uint64_t(rd()) << 32) | rd());
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (fs::path p = dir; p != fs::path(base + "/stillwater"); p = p.parent_path()) ::chmod(p.c_str(), 0700);
    // The app removes it by this name: no link in it
    const fs::path real = fs::canonical(dir, ec);
    return ec ? std::string() : real.string();
}

// "1\t...", "0\t<reason>", "2\t": a running app's answer to --stack (tools/app-host/stacks.cpp)
std::pair<char, std::string> stackAnswer(const std::vector<std::string> &argv) {
    std::string out;
    if (!spawnDetachedReading(argv, out, 40000) || out.size() < 2) return {'0', "The app didn’t answer"};
    const size_t end = out.find('\n');
    return {out[0], out.substr(2, end == std::string::npos ? end : end - 2)};
}
}  // namespace

std::vector<std::string> App::stackActionPaths() {
    const auto &items = fsModel_.items();
    if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < items.size()) return onDisk(menuPathsFor(items[size_t(menuTargetItem_)].path));
    return onDisk(getSelectedPaths());
}

void App::openStacksMenu(float anchorX, float anchorY, bool below) {
    menuTargetItem_ = -8;
    menuScroll_ = 0.f;
    float h = 8.f;
    for (const auto &e : menuEntries()) h += e.separator ? 7.f : 34.f;
    h = std::min(h, std::min(460.f, float(wl_.height) - 40.f));
    constexpr float menuW = 224.f;
    if (below) {
        menuX_ = anchorX;
        menuY_ = anchorY + 4.f;
    } else {
        menuX_ = anchorX - menuW;
        menuY_ = anchorY - h - 6.f;
    }
    anchorMenuAt(below ? anchorX + 40.f : anchorX - 16.f, anchorY);
    contextMenuOpen_ = true;
    dirty_ = true;
}

void App::openAddToStackMenu(std::vector<std::string> paths) {
    stackAddPaths_ = onDisk(std::move(paths));
    if (stackAddPaths_.empty()) return;
    menuTargetItem_ = -9;
    menuScroll_ = 0.f;
    menuX_ = float(px_);
    menuY_ = float(py_);
    contextMenuOpen_ = true;
    dirty_ = true;
}

void App::openStack(const std::string &id) {
    const auto *st = stacks_.find(id);
    if (!st) { toastError("That stack is gone."); return; }
    if (page_.open) closePage();
    navigateTo(st->uri());
}

void App::makeStack(const std::vector<std::string> &paths) {
    const auto files = onDisk(paths);
    if (files.empty()) { toastInfo("Select files, or drop them on the stacks button, to make a stack"); return; }
    const std::string id = stacks_.create(files);
    if (id.empty() || !stacks_.lastError().empty()) {
        toastError(stacks_.lastError().empty() ? std::string("Couldn’t make the stack") : stacks_.lastError());
        if (id.empty()) return;
    }
    currentStack_ = id;
    // Its page, with its name asked at once (the one suggested selected: typing replaces it)
    openStack(id);
    openStackRename(id);
}

void App::addToStack(const std::string &id, const std::vector<std::string> &paths) {
    const auto *st = stacks_.find(id);
    if (!st) { toastError("That stack is gone."); return; }
    if (st->fromApp()) {
        currentStack_ = id;
        offerToAppStack(*st, paths);
        return;
    }
    const std::string name = st->name;
    const int n = stacks_.add(id, onDisk(paths));
    if (!stacks_.lastError().empty()) toastError(stacks_.lastError());
    currentStack_ = id;
    if (n == 0) toastInfo("Already in “" + name + "”");
    else if (shownStackId_ == id) toastInfo("Added " + itemsText(size_t(n)));
    else toastInfo("Added " + itemsText(size_t(n)) + " to “" + name + "”", "stack:" + id, "Show");
    stacksChanged();
}

void App::removeFromStack(const std::string &id, const std::vector<std::string> &paths) {
    const auto *st = stacks_.find(id);
    if (!st || st->fromApp() || paths.empty()) return;
    const std::string name = st->name;
    auto before = stacks_.remove(id, paths);
    if (!stacks_.lastError().empty()) toastError(stacks_.lastError());
    if (!before) return;
    stackUndo_ = std::move(before);
    const bool gone = stacks_.find(id) == nullptr;
    toastInfo(gone ? "Removed the stack “" + name + "”" : "Removed " + itemsText(paths.size()) + " from “" + name + "”",
              "stackundo", "Undo");
    stacksChanged();
}

void App::openStackRename(const std::string &id) {
    const auto *st = stacks_.find(id);
    if (!st || st->fromApp()) return;
    nameDlg_ = {};
    nameDlg_.open = true;
    nameDlg_.mode = NameDialog::StackName;
    nameDlg_.path = id;
    nameDlg_.edit.set(st->name, monoMs());
    nameDlg_.edit.all = true;
    contextMenuOpen_ = false;
    focus(4);
    dirty_ = true;
}

void App::offerToAppStack(const StackStore::Stack &st, const std::vector<std::string> &given) {
    std::vector<std::string> paths;
    std::vector<std::string> wrongKind;
    for (const auto &p : onDisk(given)) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec)) wrongKind.push_back(p);
        else if (st.takes(FsModel::detectMime(baseOf(p)))) paths.push_back(p);
        else wrongKind.push_back(p);
    }
    if (paths.empty()) {
        if (st.accepts.empty()) toastInfo("“" + st.name + "” doesn’t take files: " + st.appName + " adds to it");
        else toastInfo(st.appName + " takes " + takesText(st) + " only");
        return;
    }
    OfferResult r;
    r.stackName = st.name;
    r.appName = st.appName;
    for (const auto &p : paths) r.names.push_back(baseOf(p));
    // The ones it can't take are said with the answers
    for (const auto &p : wrongKind) {
        r.names.push_back(baseOf(p));
        r.taken.push_back(0);
        r.why.push_back(st.appName + " takes " + takesText(st) + " only");
    }
    std::vector<std::string> argv = {"stillwater-app", st.pkg, st.app, "--offer", st.id.substr(st.id.rfind('/') + 1), "--files"};
    argv.insert(argv.end(), paths.begin(), paths.end());
    ++offersRunning_;
    toastInfo("Offering " + (paths.size() == 1 ? "“" + baseOf(paths.front()) + "”" : std::to_string(paths.size()) + " files") + " to " + st.appName + "…");
    r.toast = toastSeq_;
    std::thread([box = offers_, w = waker_, argv, r, n = paths.size()]() mutable {
        std::string out;
        r.started = spawnDetachedReading(argv, out, 40000);
        // "<index>\t<1|0>\t<reason>" per file, in the order given
        std::vector<int> taken(n, -1);
        std::vector<std::string> why(n);
        std::stringstream in(out);
        for (std::string line; std::getline(in, line);) {
            const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
            if (b == std::string::npos) continue;
            const size_t i = size_t(std::strtoul(line.substr(0, a).c_str(), nullptr, 10));
            if (i >= n) continue;
            taken[i] = line.substr(a + 1, b - a - 1) == "1" ? 1 : 0;
            why[i] = line.substr(b + 1);
        }
        r.taken.insert(r.taken.begin(), taken.begin(), taken.end());
        r.why.insert(r.why.begin(), why.begin(), why.end());
        { std::lock_guard lk(box->mu); box->done.push_back(std::move(r)); }
        if (w) w->wake();
    }).detach();
}

// The apps' answers, in place of the "Offering…" toast: what was taken, then each reason a file
// was turned down ("Broken.png: Not a picture…", "2 files: …")
void App::adoptOffers() {
    std::vector<OfferResult> done;
    { std::lock_guard lk(offers_->mu); done.swap(offers_->done); }
    std::vector<std::pair<bool, std::string>> edits;
    { std::lock_guard lk(stackEdits_->mu); edits.swap(stackEdits_->done); }
    for (const auto &[error, text] : edits) {
        if (text.empty()) continue;
        if (error) toastError(text);
        else toastInfo(text);
    }
    if (!edits.empty()) {
        stacks_.reloadIfChanged();
        stacksChanged();
    }
    for (const auto &r : done) {
        --offersRunning_;
        std::erase_if(toasts_, [&](const Toast &t) { return t.id == r.toast; });
        if (!r.started) { toastError("Couldn’t start " + r.appName); continue; }
        std::vector<size_t> took;
        std::vector<std::pair<std::string, std::vector<size_t>>> refused;  // reason, files
        for (size_t i = 0; i < r.names.size(); ++i) {
            if (r.taken[i] == 1) { took.push_back(i); continue; }
            const std::string why = r.taken[i] < 0 || r.why[i].empty() ? r.appName + " didn’t answer" : r.why[i];
            auto at = std::find_if(refused.begin(), refused.end(), [&](const auto &x) { return x.first == why; });
            if (at == refused.end()) refused.push_back({why, {i}});
            else at->second.push_back(i);
        }
        if (!took.empty())
            toastInfo(r.appName + " took " + (took.size() == 1 ? "“" + r.names[took.front()] + "”" : std::to_string(took.size()) + " files"));
        for (const auto &[why, which] : refused)
            toastError((which.size() == 1 ? r.names[which.front()] : std::to_string(which.size()) + " files") + ": " + why);
    }
    if (!done.empty()) {
        // The app's publish lands a moment after its answers
        stacks_.reloadIfChanged();
        stacksChanged();
    }
}

// ── An item edited in another app ──
void App::askEditStackItem(const FileItem &item) {
    openWithStackKey_ = item.stackKey;
    openOpenWith({item.path});
}

void App::editStackItem(const std::string &path, const std::string &desktop) {
    const auto *st = shownStack();
    if (!st || !st->fromApp()) return;
    const auto &items = fsModel_.items();
    const auto it = std::find_if(items.begin(), items.end(), [&](const FileItem &f) { return f.path == path && !f.stackKey.empty(); });
    if (it == items.end()) return;
    std::string name = it->name;
    std::replace(name.begin(), name.end(), '/', '-');
    if (name.empty() || name[0] == '.') name = "_" + name;
    const std::vector<std::string> base = {"stillwater-app", st->pkg, st->app, "--stack"};
    const std::string stack = st->id.substr(st->id.rfind('/') + 1);
    toastInfo("Opening a copy of “" + it->name + "”…");
    std::thread([box = stackEdits_, w = waker_, base, stack, desktop, path, name, pkg = st->pkg, key = it->stackKey, bytes = uint64_t(it->sizeBytes)] {
        namespace fs = std::filesystem;
        const auto with = [&](std::vector<std::string> more) {
            auto a = base;
            a.insert(a.end(), more.begin(), more.end());
            return a;
        };
        std::string problem;
        std::error_code ec;
        const std::string dir = editFolder(pkg, path.rfind("/proc/", 0) == 0, bytes), copy = dir + "/" + name;
        if (dir.empty() || !fs::copy_file(path, copy, ec)) {
            problem = "Couldn’t copy it: " + (ec ? ec.message() : std::string("no folder for it"));
        } else {
            ::chmod(copy.c_str(), 0600);
            const auto [ok, why] = stackAnswer(with({"edit", stack, key, copy}));
            if (ok != '1') problem = why;
            else if (!spawnDetachedThen(DesktopApps::launchCommand(desktop, {copy}), with({"closed", stack, key}))) {
                problem = "Couldn’t start that app";
                stackAnswer(with({"discard", stack, key}));
            }
        }
        if (!problem.empty() && !dir.empty()) fs::remove_all(dir, ec);
        { std::lock_guard lk(box->mu); box->done.push_back({true, problem}); }
        if (w) w->wake();
    }).detach();
}

std::vector<const FileItem *> App::stackItemsOut() const {
    std::vector<const FileItem *> all, selected;
    if (!inAppStack()) return all;
    for (const auto &f : fsModel_.items())
        if (f.editing && !f.stackKey.empty()) {
            all.push_back(&f);
            if (selectedPaths_.count(f.path)) selected.push_back(&f);
        }
    return selected.empty() ? all : selected;
}

void App::endStackEdits(bool discard) {
    const auto *st = shownStack();
    const auto out = stackItemsOut();
    if (!st || out.empty()) return;
    std::vector<std::pair<std::string, std::string>> which;  // key, name
    for (const auto *f : out) which.push_back({f->stackKey, f->name});
    const auto go = [this, discard, which, pkg = st->pkg, app = st->app, appName = st->appName, stack = st->id.substr(st->id.rfind('/') + 1)] {
        std::thread([box = stackEdits_, w = waker_, discard, which, pkg, app, appName, stack] {
            for (const auto &[key, name] : which) {
                const auto [ok, said] = stackAnswer({"stillwater-app", pkg, app, "--stack", discard ? "discard" : "done", stack, key});
                std::string text;
                if (ok == '0') text = name + ": " + said;
                else if (ok == '2') text = appName + " is still taking in “" + name + "”";
                else if (discard) text = "“" + name + "” is as it was";
                else text = said == "unchanged" ? "“" + name + "” wasn’t changed" : appName + " took the edited “" + name + "”";
                { std::lock_guard lk(box->mu); box->done.push_back({ok == '0', text}); }
                if (w) w->wake();
            }
        }).detach();
    };
    if (!discard) { go(); return; }
    askConfirm("Discard the changes?", "What the other app saved in " + (which.size() == 1 ? "“" + which.front().second + "”" : itemsText(which.size())) +
               " is lost. In " + st->appName + " it stays as it was.", "Discard", go);
}

void App::openStackApp(const StackStore::Stack &st) {
    if (!spawnDetached({"stillwater-app", st.pkg, st.app})) toastError("Couldn’t start " + st.appName);
}

// The shown stack follows a change, here or in another window: renamed (a new address, in the
// history too), files gone from it (out of the selection), or gone (back to where it was opened from)
void App::stacksChanged() {
    dirty_ = true;
    if (!fsModel_.isStack()) return;
    const std::string old = currentPath_;
    if (!shownStackId_.empty() && fsModel_.followStack(shownStackId_)) {
        currentPath_ = fsModel_.currentPath();
        if (currentPath_ != old) {
            for (auto &h : history_) if (h == old) h = currentPath_;
            pathEdit_.set(currentPath_, monoMs());
        }
        crumbs_ = fsModel_.crumbs();
        std::unordered_set<std::string> have;
        for (const auto &it : fsModel_.items()) have.insert(it.path);
        std::erase_if(selectedPaths_, [&](const std::string &p) { return !have.count(p); });
        if (selectedItem_ >= int(fsModel_.items().size())) selectedItem_ = -1;
        return;
    }
    // Gone: out of the history, back to the place before it
    std::vector<std::string> kept;
    int at = -1;
    for (int i = 0; i < int(history_.size()); ++i) {
        if (history_[size_t(i)] == old) continue;
        kept.push_back(history_[size_t(i)]);
        if (i < historyIndex_) at = int(kept.size()) - 1;
    }
    if (at < 0) {
        kept.insert(kept.begin(), "recent:///");
        at = 0;
    }
    history_ = std::move(kept);
    historyIndex_ = at;
    shownStackId_.clear();
    navigateTo(history_[size_t(at)], false);
    if (currentPath_ == old) navigateTo(FsModel::getHomeDir());
}

// The toolbar above a stack's files (in the strip's place)
void App::drawStackBar(float left, float w) {
    const kit::Ui::Group told(ui_, "strip", kit::Role::ToolBar, "Stack");
    const auto &P = ui_.pal();
    const float top = kTitlebarH, h = stripH_;
    const Box bar{left, top, w, h};
    fill(ui_, bar, 0, P.windowBody);
    fill(ui_, {left, top + h - 1.f, w, 1.f}, 0, fade(P.outlineVariant, 0.45f));
    ui_.hit("stackbar", bar, 0, kClick | kNoHover);  // its gaps aren't the folder's background
    const auto *st = shownStack();
    if (!st) return;
    const float cy = top + h * 0.5f;

    // Right to left: the stack's own actions, then what's for the selection
    float rx = left + w - 12.f;
    const auto button = [&](const char *id, const char *icon, const char *tip, bool destructive = false) {
        rx -= 36.f;
        IconButtonSpec spec{.icon = icon, .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true, .tip = tip};
        if (destructive) spec.iconColor = P.errorColor;
        iconButton(ui_, id, rx, cy - 18.f, spec);
        rx -= 4.f;
    };
    const auto out = stackItemsOut();
    if (!out.empty()) {
        // Being edited in another app: back into this one, or not
        button("stackbar/editdiscard", "undo", "Discard the changes");
        const PillSpec done{.text = out.size() == 1 ? std::string("Done editing") : "Done editing " + std::to_string(out.size()), .icon = "check", .variant = PillVariant::Filled};
        const float pw = pillWidth(ui_, done);
        rx -= pw + 4.f;
        pillButton(ui_, "stackbar/editdone", rx, cy - pillHeight(done) * 0.5f, done);
        rx -= 8.f;
    }
    if (st->fromApp()) {
        // The app's: it decides what's in it. Open it there; offer it the copied files
        button("stackbar/copy", "content_copy", "Copy the stack’s address");
        const PillSpec open{.text = "Open in " + st->appName, .icon = "open_in_new", .variant = PillVariant::Tonal};
        const float pw = pillWidth(ui_, open);
        if (rx - pw - 8.f > left + 200.f) {
            rx -= pw + 4.f;
            pillButton(ui_, "stackbar/openapp", rx, cy - pillHeight(open) * 0.5f, open);
            rx -= 8.f;
        }
        if (canPaste() && !st->accepts.empty()) button("stackbar/paste", "content_paste", "Offer the copied files (Ctrl V)");
    } else {
        button("stackbar/delete", "delete_sweep", "Remove the stack", true);
        button("stackbar/copy", "content_copy", "Copy the stack’s address");
        button("stackbar/rename", "edit", "Rename the stack");
        if (canPaste()) button("stackbar/paste", "content_paste", "Add the copied files (Ctrl V)");
    }
    if (selectionCount() > 0 && !st->fromApp()) {
        const PillSpec spec{.text = "Remove " + itemsText(size_t(selectionCount())), .icon = "remove",
                            .variant = PillVariant::Tonal};
        const float pw = pillWidth(ui_, spec);
        if (rx - pw - 8.f > left + 200.f) {
            rx -= pw + 4.f;
            pillButton(ui_, "stackbar/remove", rx, cy - pillHeight(spec) * 0.5f, spec);
            rx -= 8.f;
        }
    }

    // Left: its mark, its name (the menu of stacks: switch, or make another), its address and size
    const Box mark{left + 16.f, cy - 20.f, 40.f, 40.f};
    fill(ui_, mark, ui_.shapeRadius(40.f), P.secondaryContainer);
    glyph(ui_, st->fromApp() && !st->appIcon.empty() && st->appIcon.find('/') == std::string::npos ? st->appIcon.c_str() : "stacks",
          mark.cx(), mark.cy(), 22, P.colorOnSecondaryContainer);

    const float tx = mark.right() + 14.f;
    const float maxW = std::max(60.f, rx - 12.f - tx);
    const float nameW = std::min(textWidth(ui_, st->name, type::titleMedium), maxW - 28.f);
    const Box title{tx - 8.f, top + 8.f, nameW + 16.f + 24.f, 28.f};
    stackBarTitleBox_ = title;
    stateLayer(ui_, "stackbar/switch", title, radiusSm, P.colorOnSurface);
    text(ui_, kit::elided(ui_, st->name, type::titleMedium, nameW), tx, midBaseline(ui_, type::titleMedium, title.y, title.h),
         type::titleMedium, P.colorOnSurface);
    glyph(ui_, "expand_more", tx + nameW + 12.f, title.cy(), 20, P.colorOnSurfaceVariant);

    size_t missing = 0;
    for (const auto &it : fsModel_.items()) missing += it.missing;
    std::string sub = st->uri() + "  ·  " + itemsText(st->items.size());
    if (st->fromApp()) sub = "In " + st->appName + "  ·  " + itemsText(st->items.size()) + (offersRunning_ ? "  ·  offering…" : "");
    std::string turnedDown;
    for (const auto &i : st->items)
        if (i.editing && !i.why.empty()) turnedDown = i.name + ": " + i.why;
    if (!turnedDown.empty()) {
        label(ui_, turnedDown, {tx, top + 36.f, maxW, 20.f}, type::bodySmall, P.errorColor);
        return;
    }
    label(ui_, sub, {tx, top + 36.f, maxW, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
    if (const float subW = textWidth(ui_, sub, type::bodySmall); missing && subW < maxW - 40.f)
        label(ui_, "  ·  " + std::to_string(missing) + " not found", {tx + subW, top + 36.f, maxW - subW, 20.f}, type::bodySmall,
              P.errorColor);
}

}  // namespace files
