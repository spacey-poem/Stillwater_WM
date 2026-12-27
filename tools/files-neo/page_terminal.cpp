// The item page's terminal: docked at the bottom of every item's page, in the item's folder (app.hpp,
// term_): where a package installs (package_page.cpp) and the permissions card's sudo runs
// (page_perms.cpp). Each page opens with it folded; only a command it is given unfolds it.
//
//   ┌ >_ Terminal   ~/Downloads                              ⤢  ⌄ ┐   the bar: a click folds/unfolds
//   │ akhil@host ~/Downloads $ _                                     │   kit::Terminal (libvterm)
//   └────────────────────────────────────────────────────────────────┘
//
// One shell for the window, started the first time it unfolds, in the folder shown. Stepping to
// another folder's page sends it there with a cd, only when the shell sits at its prompt with
// nothing typed (so nothing of yours is clobbered); else the bar says where it is. It stays up
// while the page is closed and reopened; it ends with the window, or when its shell exits
// (Restart in the bar). A click in it gives it the keyboard (Escape included: vim's); a click
// anywhere else on the page takes the keyboard back.
#include "app.hpp"
#include "spawn.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <algorithm>
#include <cmath>
#include <thread>

namespace files {
using namespace kit;

namespace {
constexpr float kTermBarH = 44.f;

// A word for the shell, single-quoted
std::string shellQuote(const std::string &s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}
}  // namespace

bool App::pageHasTerminal(const FileItem &f) const {
    // Every item's page has one (folded until asked for): sudo for its permissions, a package's install
    return !f.path.empty() && f.path[0] == '/' && !page_.selection &&
           !inTrashView() && !inArchive() && !pick_;
}

std::string App::pageTermDirOf(const FileItem &f) {
    if (f.isDir) return f.path;
    const size_t slash = f.path.rfind('/');
    return slash == 0 ? std::string("/") : f.path.substr(0, slash);
}

float App::pageTermHeight(float bodyH) const {
    if (!termOpen_) return kTermBarH;
    if (termTall_) return std::max(kTermBarH, bodyH);
    return std::clamp(std::round(bodyH * 0.42f), std::min(bodyH, 200.f), 440.f);
}

void App::pageTermStart(const std::string &dir) {
    if (term_ && term_->started() && !term_->exited()) return;
    term_ = std::make_shared<kit::Terminal>(wakeFn());
    term_->copy = [this](const std::string &s) {
        copyText(s);
        toastInfo("Copied");
    };
    term_->pasteRequest = [this] {
        // wl-paste off the window's thread (a slow clipboard owner must not stall it)
        std::thread([weak = std::weak_ptr<kit::Terminal>(term_)] {
            std::string out;
            runWait({"wl-paste", "-n", "-t", "text"}, &out);
            if (auto t = weak.lock(); t && !out.empty()) t->queuePaste(out);
        }).detach();
    };
    kit::Terminal::Options o;
    o.cwd = dir;
    o.fontSize = 13.f;
    std::string err;
    if (!term_->start(o, 12, 100, &err)) {
        toastError(err.empty() ? "Couldn’t start a shell" : err);
        term_.reset();
        return;
    }
    termDir_ = dir;
}

void App::pageTermRun(const std::string &command) {
    const int idx = pageIndex();
    if (idx < 0) return;
    termOpen_ = true;
    termFocus_ = true;
    const std::string dir = pageTermDirOf(fsModel_.items()[size_t(idx)]);
    pageTermStart(dir);
    if (!term_) return;
    if (term_->busy()) { toastInfo("The terminal is busy: try again when it’s at its prompt"); return; }
    // At its prompt first (a shell just started isn't yet): typed before it, the line shows twice
    if (term_->lineTyped()) term_->sendWhenQuiet("\x05\x15");  // what was typed (Ctrl+E, Ctrl+U): the command replaces it
    if (term_->cwd() != dir) term_->sendWhenQuiet(" cd -- " + shellQuote(dir) + "\r");
    termDir_ = dir;
    term_->sendWhenQuiet(command + "\r");
    dirty_ = true;
}

void App::pageTerminal(kit::Box dock, const FileItem &f) {
    const kit::Ui::Group told(ui_, "pageTerminal", kit::Role::ToolBar, "Terminal");
    const auto &P = ui_.pal();
    const bool live = page_.open;
    fill(ui_, dock, 0, P.dark ? P.surfaceContainerLowest : P.surfaceContainerLow);
    fill(ui_, {dock.x, dock.y, dock.w, 1.f}, 0, fade(P.outlineVariant, 0.5f));
    if (live) ui_.hit("page/term/dock", dock, 0, kClick | kNoHover);

    const std::string dir = pageTermDirOf(f);
    // Unfolded on this folder: the shell goes there, if it's free to
    if (termOpen_ && live) {
        pageTermStart(dir);
        if (term_ && !term_->exited() && termDir_ != dir && !term_->busy() && !term_->lineTyped()) {
            if (term_->cwd() != dir) term_->send(" cd -- " + shellQuote(dir) + "\r");  // a leading space: kept out of history
            termDir_ = dir;
        }
    }

    // A command finished: what it may have changed (git's status, a package's standing) is read again
    if (term_ && live) {
        const bool busy = term_->busy();
        if (termWasBusy_ && !busy) {
            if (f.isDir) requestProject(f.path, true);
            else if (pageDocKind(f) == doc::Kind::Windows) winTermIdle(f.path);
            else packageTermIdle(f.path);
            details_.invalidate();  // a chmod / chown there: the permissions card reads it again
        }
        termWasBusy_ = busy;
    }

    // ── The bar ──
    const Box bar{dock.x, dock.y, dock.w, kTermBarH};
    float rx = bar.right() - 12.f;
    auto barButton = [&](const std::string &id, const std::string &icon, const std::string &tip) {
        rx -= 36.f;
        iconButton(ui_, live ? id : "peek/" + id, rx, bar.y + 4.f,
                   {.icon = icon, .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true, .tip = tip});
        rx -= 2.f;
    };
    barButton("page/term/fold", termOpen_ ? "expand_more" : "expand_less", termOpen_ ? "Fold the terminal" : "Open the terminal");
    if (termOpen_) {
        barButton("page/term/tall", termTall_ ? "close_fullscreen" : "open_in_full", termTall_ ? "Back to the page" : "The whole page");
        if (term_ && term_->exited()) barButton("page/term/restart", "restart_alt", "Start a new shell here");
    }
    const Box toggle{bar.x, bar.y, std::max(0.f, rx - bar.x - 8.f), bar.h};
    if (live) {
        stateLayer(ui_, "page/term/bar", toggle, 0.f, P.colorOnSurface, {.zoomHover = false});
        ui_.tip("page/term/bar", termOpen_ ? "Fold the terminal" : "A terminal in this folder");
    }
    glyph(ui_, "terminal", bar.x + 28.f, bar.cy(), 20, termFocus_ && termOpen_ ? P.primary : P.colorOnSurfaceVariant);
    text(ui_, "Terminal", bar.x + 48.f, midBaseline(ui_, type::labelLarge, bar.y, bar.h), type::labelLarge, P.colorOnSurface);
    {
        std::string where;
        if (term_ && term_->exited()) where = "Ended (" + std::to_string(term_->exitStatus()) + ")";
        else if (term_ && term_->started()) {
            const std::string cwd = term_->cwd();
            where = FsModel::collapseHome(cwd.empty() ? termDir_ : cwd);
            if (term_->busy()) where += "  ·  running";
            else if (cwd != dir && termOpen_) where += "  ·  not this folder (something typed)";
        } else {
            where = FsModel::collapseHome(dir);
        }
        const float lx = bar.x + 48.f + textWidth(ui_, "Terminal", type::labelLarge) + 14.f;
        text(ui_, elided(ui_, where, type::bodySmall, std::max(20.f, toggle.right() - lx - 8.f)), lx,
             midBaseline(ui_, type::bodySmall, bar.y, bar.h), type::bodySmall, P.colorOnSurfaceVariant);
    }
    if (!termOpen_ || dock.h <= kTermBarH + 8.f) { termGrid_ = {}; return; }

    // ── The cells ──
    const Box grid{dock.x + 10.f, bar.bottom(), dock.w - 20.f, dock.bottom() - bar.bottom() - 8.f};
    termGrid_ = grid;
    if (!term_) return;
    if (termFocus_) stroke(ui_, grid.inset(-2.f), 8.f, 1.f, fade(P.primary, 0.45f));
    Ui::Scope clip(ui_, grid);
    term_->draw(ui_, live ? "page/term/grid" : "peek/term/grid", grid, termFocus_ && live);
}

bool App::pageTermButton(const kit::Event &e, uint32_t b, bool down) {
    if (e.is("page/term/grid")) {
        if (!term_) return true;
        const uint32_t mods = input_.mods();
        if (down && e.kind == Event::Press) {
            termFocus_ = true;
            term_->press(e.x, e.y, b, mods);
        } else if (!down) {
            term_->release(e.x, e.y, b);
        }
        dirty_ = true;
        return true;
    }
    if (e.kind != Event::Click) return e.under("page/term/");
    if (e.is("page/term/bar") || e.is("page/term/fold")) {
        termOpen_ = !termOpen_;
        termFocus_ = termOpen_;
        termUserFolded_ = !termOpen_;
        if (!termOpen_) termTall_ = false;
    } else if (e.is("page/term/tall")) {
        termTall_ = !termTall_;
        termFocus_ = true;
    } else if (e.is("page/term/restart")) {
        term_.reset();
        termFocus_ = true;
        if (const int idx = pageIndex(); idx >= 0) pageTermStart(pageTermDirOf(fsModel_.items()[size_t(idx)]));
    } else if (e.is("page/term/dock")) {
        // its padding: the keyboard stays where it was
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

bool App::pageTermKey(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (!term_ || !termOpen_ || !termFocus_) return false;
    if (!term_->key(sym, mods, utf8)) return false;
    dirty_ = true;
    return true;
}

bool App::pageTermWheel(double dy, int v120y, uint32_t source) {
    if (!term_ || !termOpen_ || termGrid_.w <= 0.f || !termGrid_.contains(float(px_), float(py_))) return false;
    float lines;
    if (v120y != 0) lines = float(v120y) / 120.f * 3.f;
    else lines = float(dy) / std::max(1.f, term_->cellHeight());
    (void)source;
    term_->wheel(lines, input_.mods());
    dirty_ = true;
    return true;
}

}  // namespace files
