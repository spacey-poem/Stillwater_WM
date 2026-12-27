#include "app.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>

namespace settings {
using namespace kit;

namespace {
constexpr float kTermBarH = 44.f;
constexpr float kTermMargin = 16.f;

std::string homeDir() {
    const char *h = std::getenv("HOME");
    return (h && *h) ? std::string(h) : std::string("/");
}

std::string collapseHome(const std::string &path) {
    const std::string h = homeDir();
    if (h.size() > 1 && path.rfind(h, 0) == 0 && (path.size() == h.size() || path[h.size()] == '/')) {
        return "~" + path.substr(h.size());
    }
    return path;
}

// (`brief`: on the window's thread, so a program that doesn't hand its text over is waited for a second at most.)
std::string runWlPaste(bool brief = false) {
    int pfd[2];
    if (pipe(pfd) != 0) return {};
    const pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        if (brief) execlp("timeout", "timeout", "1", "wl-paste", "-n", "-t", "text", static_cast<char *>(nullptr));
        execlp("wl-paste", "wl-paste", "-n", "-t", "text", static_cast<char *>(nullptr));
        _exit(1);
    }
    close(pfd[1]);
    std::string out;
    if (pid > 0) {
        char buf[4096];
        ssize_t n;
        while ((n = ::read(pfd[0], buf, sizeof(buf))) > 0) out.append(buf, size_t(n));
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) out.clear();
    }
    close(pfd[0]);
    return out;
}
}  // namespace

std::function<void()> App::termWakeFn() const {
    const int fd = termWakeFd_;
    return [fd] {
        if (fd < 0) return;
        const uint64_t one = 1;
        (void)!::write(fd, &one, sizeof(one));
    };
}

// The clipboard's text as one line, for a field.
std::string App::pasteLine() {
    std::string s = runWlPaste(true);
    if (s.size() > 4096) s.clear();  // not something for a field
    s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c < 32 && c != '\t' && c != '\n'; }), s.end());
    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\t' || c == '\n'; }, ' ');
    const size_t from = s.find_first_not_of(' ');
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(' ') - from + 1);
}

void App::copyText(const std::string &text) {
    if (text.empty()) return;
    int pfd[2];
    if (pipe(pfd) != 0) return;
    if (fork() == 0) {
        if (fork() == 0) {
            close(pfd[1]);
            dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
            execlp("wl-copy", "wl-copy", static_cast<char *>(nullptr));
            _exit(1);
        }
        _exit(0);
    }
    close(pfd[0]);
    (void)!::write(pfd[1], text.data(), text.size());
    close(pfd[1]);
    wait(nullptr);
}

void App::termStart() {
    if (term_ && term_->started() && !term_->exited()) return;
    term_ = std::make_shared<kit::Terminal>(termWakeFn());
    term_->copy = [this](const std::string &s) {
        copyText(s);
        notify({Notice::Info, "Copied to clipboard."});
    };
    term_->pasteRequest = [this] {
        std::thread([weak = std::weak_ptr<kit::Terminal>(term_)] {
            const std::string out = runWlPaste();
            if (auto t = weak.lock(); t && !out.empty()) t->queuePaste(out);
        }).detach();
    };
    kit::Terminal::Options o;
    o.cwd = homeDir();
    o.fontSize = 13.f;
    std::string err;
    if (!term_->start(o, 12, 80, &err)) {
        notify({Notice::Error, err.empty() ? "Couldn't start a shell." : err});
        term_.reset();
    }
}

void App::openTerminal(const std::string &command) {
    termOpen_ = true;
    termFocus_ = true;
    focus(0);
    termStart();
    if (!term_) { dirty_ = true; return; }
    if (!command.empty()) {
        if (term_->busy()) {
            notify({Notice::Info, "Terminal is busy; try again when it's at its prompt."});
        } else {
            if (term_->lineTyped()) term_->sendWhenQuiet("\x05\x15");  // Ctrl+E, Ctrl+U: clear any partial line
            term_->sendWhenQuiet(command);
        }
    }
    dirty_ = true;
}

void App::terminalOverlay() {
    const Ui::Group told(ui_, "terminal", kit::Role::Panel, "Terminal");
    const auto &P = ui_.pal();
    const float paneW = std::max(1.f, float(wl_.width) - contentLeft_);
    const float bottomY = float(wl_.height) - std::max(kTermMargin, bottom_);
    const float availH = std::max(kTermBarH, bottomY - (kTitlebarH + kTermMargin));
    const float maxW = std::max(120.f, paneW - 2.f * kTermMargin);

    float targetW = 160.f;
    float targetH = kTermBarH;
    if (!termOpen_) {
        targetW = std::min(maxW, (term_ && term_->started()) ? 220.f : 156.f);
        targetH = kTermBarH;
    } else if (termTall_) {
        targetW = maxW;
        targetH = availH;
    } else {
        targetW = std::clamp(std::round(paneW * 0.56f), std::min(maxW, 420.f), std::min(maxW, 640.f));
        targetH = std::clamp(std::round(availH * 0.45f), std::min(availH, 240.f), 420.f);
    }

    const float curW = ui_.ease("term/w", targetW, "emphasized", true);
    const float curH = ui_.ease("term/h", targetH, "emphasized", true);
    const Box dock{float(wl_.width) - kTermMargin - curW, bottomY - curH, curW, curH};
    termDock_ = dock;

    floating(dock, P.windowCard, 1.f, P.dark ? 0.92f : 0.96f);
    ui_.hit("term/dock", dock, radiusLg, kClick | kNoHover);
    Ui::Scope scope(ui_, dock);

    // ── Header bar ──
    const Box bar{dock.x, dock.y, dock.w, kTermBarH};
    float rx = bar.right() - 6.f;
    auto barButton = [&](const std::string &id, const std::string &icon, const std::string &tip) {
        rx -= 36.f;
        iconButton(ui_, id, rx, bar.y + 4.f,
                   {.icon = icon, .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true, .tip = tip});
        rx -= 2.f;
    };
    barButton("term/fold", termOpen_ ? "expand_more" : "expand_less", termOpen_ ? "Minimize terminal" : "Open terminal");
    if (termOpen_) {
        barButton("term/tall", termTall_ ? "close_fullscreen" : "open_in_full", termTall_ ? "Restore size" : "Expand terminal");
        if (term_ && term_->exited()) barButton("term/restart", "restart_alt", "Start a new shell");
    }

    const Box toggle{bar.x, bar.y, std::max(0.f, rx - bar.x - 4.f), bar.h};
    stateLayer(ui_, "term/bar", toggle, radiusLg, P.colorOnSurface, {.zoomHover = false});
    ui_.tip("term/bar", termOpen_ ? "Minimize terminal" : "Open terminal");

    glyph(ui_, "terminal", bar.x + 22.f, bar.cy(), 18, termFocus_ && termOpen_ ? P.primary : P.colorOnSurfaceVariant);
    text(ui_, "Terminal", bar.x + 38.f, midBaseline(ui_, type::labelLarge, bar.y, bar.h), type::labelLarge, P.colorOnSurface);

    std::string status;
    if (term_ && term_->exited()) {
        status = "Ended (" + std::to_string(term_->exitStatus()) + ")";
    } else if (term_ && term_->started()) {
        if (term_->busy()) status = "running";
        else if (termOpen_) {
            const std::string cwd = term_->cwd();
            status = collapseHome(cwd.empty() ? homeDir() : cwd);
        } else {
            status = "ready";
        }
    }
    if (!status.empty()) {
        const float lx = bar.x + 38.f + textWidth(ui_, "Terminal", type::labelLarge) + 12.f;
        const float availText = toggle.right() - lx - 8.f;
        if (availText > 24.f) {
            text(ui_, elided(ui_, status, type::bodySmall, availText), lx,
                 midBaseline(ui_, type::bodySmall, bar.y, bar.h), type::bodySmall, P.colorOnSurfaceVariant);
        }
    }

    if (!termOpen_ || dock.h <= kTermBarH + 12.f) {
        termGrid_ = {};
        return;
    }

    fill(ui_, {dock.x + 12.f, bar.bottom(), dock.w - 24.f, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    termStart();

    const Box grid{dock.x + 10.f, bar.bottom() + 4.f, dock.w - 20.f, dock.bottom() - bar.bottom() - 12.f};
    termGrid_ = grid;
    if (!term_ || grid.w <= 8.f || grid.h <= 8.f) return;

    if (termFocus_) stroke(ui_, grid.inset(-2.f), 8.f, 1.f, fade(P.primary, 0.45f));
    Ui::Scope gclip(ui_, grid);
    term_->draw(ui_, "term/grid", grid, termFocus_);
}

bool App::termButton(const kit::Event &e, uint32_t b, bool down) {
    if (e.is("term/grid")) {
        if (!term_) return true;
        const uint32_t mods = input_.mods();
        if (down && e.kind == Event::Press) {
            termFocus_ = true;
            focus(0);
            term_->press(e.x, e.y, b, mods);
        } else if (!down) {
            term_->release(e.x, e.y, b);
        }
        dirty_ = true;
        return true;
    }
    if (e.kind != Event::Click) return e.under("term/");
    if (e.is("term/bar") || e.is("term/fold")) {
        termOpen_ = !termOpen_;
        termFocus_ = termOpen_;
        if (termFocus_) focus(0);
        if (!termOpen_) termTall_ = false;
    } else if (e.is("term/tall")) {
        termTall_ = !termTall_;
        termFocus_ = true;
        focus(0);
    } else if (e.is("term/restart")) {
        term_.reset();
        termFocus_ = true;
        focus(0);
        termStart();
    } else if (e.is("term/dock")) {
        termFocus_ = termOpen_;
        if (termFocus_) focus(0);
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

bool App::termKey(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (!term_ || !termOpen_ || !termFocus_) return false;
    if (!term_->key(sym, mods, utf8)) return false;
    dirty_ = true;
    return true;
}

bool App::termWheel(double pixels, int value120, uint32_t source) {
    if (!term_ || !termOpen_ || termGrid_.w <= 0.f || !termGrid_.contains(float(px_), float(py_))) return false;
    float lines;
    if (value120 != 0) lines = float(value120) / 120.f * 3.f;
    else lines = float(pixels) / std::max(1.f, term_->cellHeight());
    (void)source;
    term_->wheel(lines, input_.mods());
    dirty_ = true;
    return true;
}

}  // namespace settings
