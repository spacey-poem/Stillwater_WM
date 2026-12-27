// terminal.hpp: libvterm on a pseudo-terminal, drawn with Skia.
#include "ui/kit/terminal.hpp"

#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkPaint.h"
#include "include/core/SkTextBlob.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fstream>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <xkbcommon/xkbcommon-keysyms.h>

extern "C" {
#include <vterm.h>
}

extern char **environ;

namespace stillwater::ui::kit {

namespace {
constexpr uint32_t kShift = 1u << 0, kCtrl = 1u << 1, kAlt = 1u << 2;  // MS_MOD_*

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

VTermModifier vmod(uint32_t m) {
    int v = VTERM_MOD_NONE;
    if (m & kShift) v |= VTERM_MOD_SHIFT;
    if (m & kAlt) v |= VTERM_MOD_ALT;
    if (m & kCtrl) v |= VTERM_MOD_CTRL;
    return VTermModifier(v);
}

void appendUtf8(std::string &s, uint32_t c) {
    if (c < 0x80) s += char(c);
    else if (c < 0x800) { s += char(0xC0 | (c >> 6)); s += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += char(0xE0 | (c >> 12)); s += char(0x80 | ((c >> 6) & 0x3F)); s += char(0x80 | (c & 0x3F)); }
    else { s += char(0xF0 | (c >> 18)); s += char(0x80 | ((c >> 12) & 0x3F)); s += char(0x80 | ((c >> 6) & 0x3F)); s += char(0x80 | (c & 0x3F)); }
}

uint32_t firstCodepoint(const std::string &s) {
    if (s.empty()) return 0;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    uint32_t cp = c & (0x3F >> n);
    for (int i = 1; i <= n && i < int(s.size()); ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[size_t(i)]) & 0x3F);
    return cp;
}

bool wordChar(uint32_t c) {
    if (c == 0) return false;
    if (c > 127) return true;
    return std::isalnum(int(c)) || std::strchr("-_./~+:@%#=?&", int(c)) != nullptr;
}

// The 16 colours, tuned to sit on the theme's surface (dark, then light)
const uint8_t kDark16[16][3] = {
    {0x2b, 0x2d, 0x33}, {0xf2, 0x8b, 0x82}, {0x8b, 0xd5, 0x9a}, {0xf1, 0xd0, 0x7a}, {0x8a, 0xb4, 0xf8}, {0xd0, 0xa6, 0xf5},
    {0x78, 0xd9, 0xd0}, {0xd6, 0xd8, 0xde}, {0x6c, 0x70, 0x78}, {0xff, 0xa8, 0xa0}, {0xa8, 0xe8, 0xb4}, {0xff, 0xe0, 0x99},
    {0xa8, 0xc7, 0xfa}, {0xe0, 0xc0, 0xff}, {0x9c, 0xec, 0xe4}, {0xf5, 0xf6, 0xf8}};
const uint8_t kLight16[16][3] = {
    {0x20, 0x22, 0x26}, {0xc0, 0x26, 0x2d}, {0x1f, 0x7a, 0x3a}, {0x8a, 0x62, 0x00}, {0x1f, 0x5f, 0xc0}, {0x86, 0x3e, 0xb5},
    {0x0b, 0x7a, 0x75}, {0x5c, 0x60, 0x68}, {0x6c, 0x70, 0x78}, {0xd9, 0x35, 0x3c}, {0x2a, 0x91, 0x4a}, {0xa0, 0x74, 0x00},
    {0x2f, 0x6f, 0xd8}, {0x9a, 0x50, 0xcc}, {0x13, 0x8f, 0x89}, {0x30, 0x33, 0x38}};

SkColor4f sk(const Rgba &c) { return {c.r, c.g, c.b, c.a}; }
}  // namespace

struct Terminal::Impl {
    VTerm *vt = nullptr;
    VTermScreen *screen = nullptr;
    VTermState *state = nullptr;
    std::deque<std::vector<VTermScreenCell>> sb;   // back(): the line just above the screen
    size_t sbMax = 5000;
    bool altscreen = false;
    int mouseMode = 0;
    bool cursorVisible = true;
    int cursorShape = VTERM_PROP_CURSORSHAPE_BLOCK;
    VTermPos cursor{0, 0};
    bool dark = true;
    uint32_t themeKey = ~0u;
    bool damaged = true;
    std::string titleBuf;
    // fonts
    sk_sp<SkTypeface> regular, bold, italic, boldItalic;
    float fontSize = 0.f;
    float ascent = 0.f;

    ~Impl() { if (vt) vterm_free(vt); }

    VTermScreenCell cell(int line, int col) const {
        VTermScreenCell c{};
        if (line >= 0) {
            vterm_screen_get_cell(screen, {line, col}, &c);
            return c;
        }
        const long i = long(sb.size()) + line;
        if (i < 0) return c;
        const auto &row = sb[size_t(i)];
        if (col < int(row.size())) return row[size_t(col)];
        c.width = 1;
        return c;
    }
};

// libvterm's callbacks into the Terminal
struct TerminalCallbacks {
    static int damage(VTermRect, void *u) { static_cast<Terminal *>(u)->d_->damaged = true; return 1; }
    static int moverect(VTermRect, VTermRect, void *u) { static_cast<Terminal *>(u)->d_->damaged = true; return 1; }
    static int movecursor(VTermPos pos, VTermPos, int visible, void *u) {
        auto *d = static_cast<Terminal *>(u)->d_.get();
        d->cursor = pos;
        d->cursorVisible = visible;
        d->damaged = true;
        return 1;
    }
    static int settermprop(VTermProp prop, VTermValue *val, void *u) {
        auto *t = static_cast<Terminal *>(u);
        auto *d = t->d_.get();
        switch (prop) {
        case VTERM_PROP_CURSORVISIBLE: d->cursorVisible = val->boolean; break;
        case VTERM_PROP_CURSORSHAPE: d->cursorShape = val->number; break;
        case VTERM_PROP_ALTSCREEN: d->altscreen = val->boolean; t->viewOffset_ = 0; break;
        case VTERM_PROP_MOUSE: d->mouseMode = val->number; break;
        case VTERM_PROP_TITLE:
            if (val->string.initial) d->titleBuf.clear();
            d->titleBuf.append(val->string.str, val->string.len);
            if (val->string.final) t->title_ = d->titleBuf;
            break;
        default: break;
        }
        d->damaged = true;
        return 1;
    }
    static int bell(void *) { return 1; }
    static int sb_pushline(int cols, const VTermScreenCell *cells, void *u) {
        auto *t = static_cast<Terminal *>(u);
        auto *d = t->d_.get();
        // trailing blanks aren't kept
        int n = cols;
        while (n > 0 && cells[n - 1].chars[0] == 0 && VTERM_COLOR_IS_DEFAULT_BG(&cells[n - 1].bg)) --n;
        d->sb.emplace_back(cells, cells + n);
        if (d->sb.size() > d->sbMax) d->sb.pop_front();
        // Lines are numbered from the screen's top (the scrollback below 0): the selection moves up with its text
        --t->selAL;
        --t->selBL;
        if (t->viewOffset_ > 0) t->viewOffset_ = std::min<int>(t->viewOffset_ + 1, int(d->sb.size()));
        return 1;
    }
    static int sb_popline(int cols, VTermScreenCell *cells, void *u) {
        auto *t = static_cast<Terminal *>(u);
        auto *d = t->d_.get();
        if (d->sb.empty()) return 0;
        const auto &row = d->sb.back();
        for (int i = 0; i < cols; ++i) {
            if (i < int(row.size())) cells[i] = row[size_t(i)];
            else {
                cells[i] = VTermScreenCell{};
                cells[i].width = 1;
                vterm_state_get_default_colors(d->state, &cells[i].fg, &cells[i].bg);
            }
        }
        d->sb.pop_back();
        ++t->selAL;
        ++t->selBL;
        return 1;
    }
    static int sb_clear(void *u) {
        auto *t = static_cast<Terminal *>(u);
        t->d_->sb.clear();
        t->viewOffset_ = 0;
        t->selOn_ = false;
        return 1;
    }
    static void output(const char *s, size_t len, void *u) { static_cast<Terminal *>(u)->write(s, len); }
};

static const VTermScreenCallbacks kScreenCallbacks = {
    TerminalCallbacks::damage,     TerminalCallbacks::moverect, TerminalCallbacks::movecursor,
    TerminalCallbacks::settermprop, TerminalCallbacks::bell,    nullptr,
    TerminalCallbacks::sb_pushline, TerminalCallbacks::sb_popline, TerminalCallbacks::sb_clear,
};

Terminal::Terminal(std::function<void()> wake) : d_(std::make_unique<Impl>()), wake_(std::move(wake)) {}

Terminal::~Terminal() { hangUp(); }

void Terminal::hangUp() {
    if (stopPipe_[1] >= 0) {
        const char c = 0;
        (void)!::write(stopPipe_[1], &c, 1);
    }
    if (reader_.joinable()) reader_.join();
    for (int &fd : stopPipe_) if (fd >= 0) { ::close(fd); fd = -1; }
    if (pid_ > 0 && !exited_) {
        ::kill(-pid_, SIGHUP);  // its session (setsid made it the leader)
        ::kill(pid_, SIGHUP);
        // Reaped off the window's thread: a shell that ignores the hangup gets SIGKILL after 3 s
        std::thread([pid = pid_] {
            for (int i = 0; i < 30; ++i) {
                if (::waitpid(pid, nullptr, WNOHANG) != 0) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }).detach();
    }
    if (master_ >= 0) { ::close(master_); master_ = -1; }
}

bool Terminal::start(const Options &o, int rows, int cols, std::string *err) {
    if (pid_ > 0) return true;
    rows_ = std::max(2, rows);
    cols_ = std::max(10, cols);
    fontSize_ = o.fontSize;
    d_->sbMax = o.scrollback;

    // The program, its arguments and environment: made before the fork (no allocation after it)
    std::vector<std::string> argv = o.argv;
    std::string path;
    if (argv.empty()) {
        const char *sh = std::getenv("SHELL");
        std::string shell = sh && *sh ? sh : "";
        if (shell.empty()) {
            if (const passwd *pw = ::getpwuid(::getuid()); pw && pw->pw_shell && *pw->pw_shell) shell = pw->pw_shell;
        }
        if (shell.empty() || ::access(shell.c_str(), X_OK) != 0) shell = "/bin/sh";
        path = shell;
        argv = {shell.substr(shell.rfind('/') + 1)};
    } else if (argv[0].find('/') != std::string::npos) {
        path = argv[0];
    } else {
        const char *p = std::getenv("PATH");
        std::string all = p ? p : "/usr/local/bin:/usr/bin:/bin";
        size_t s = 0;
        while (s <= all.size()) {
            const size_t e = all.find(':', s);
            const std::string dir = all.substr(s, e == std::string::npos ? std::string::npos : e - s);
            const std::string full = (dir.empty() ? "." : dir) + "/" + argv[0];
            if (::access(full.c_str(), X_OK) == 0) { path = full; break; }
            if (e == std::string::npos) break;
            s = e + 1;
        }
        if (path.empty()) { if (err) *err = "No " + argv[0] + " to run"; return false; }
    }
    std::vector<std::string> env;
    auto overridden = [&](const char *kv) {
        const char *eq = std::strchr(kv, '=');
        const size_t n = eq ? size_t(eq - kv) : std::strlen(kv);
        for (const auto &[k, v] : o.env) if (k.size() == n && k.compare(0, n, kv, n) == 0) return true;
        for (const char *k : {"TERM", "COLORTERM", "TERM_PROGRAM", "COLUMNS", "LINES"})
            if (std::strlen(k) == n && std::strncmp(k, kv, n) == 0) return true;
        return false;
    };
    for (char **e = environ; e && *e; ++e) if (!overridden(*e)) env.emplace_back(*e);
    env.emplace_back("TERM=xterm-256color");
    env.emplace_back("COLORTERM=truecolor");
    env.emplace_back("TERM_PROGRAM=stillwater");
    for (const auto &[k, v] : o.env) env.push_back(k + "=" + v);
    std::vector<char *> cargv, cenv;
    for (auto &a : argv) cargv.push_back(a.data());
    cargv.push_back(nullptr);
    for (auto &e : env) cenv.push_back(e.data());
    cenv.push_back(nullptr);
    const std::string cwd = o.cwd;

    const int m = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (m < 0 || ::grantpt(m) != 0 || ::unlockpt(m) != 0) {
        if (err) *err = std::string("No pseudo-terminal: ") + std::strerror(errno);
        if (m >= 0) ::close(m);
        return false;
    }
    char slave[128];
    if (::ptsname_r(m, slave, sizeof slave) != 0) {
        if (err) *err = "No pseudo-terminal name";
        ::close(m);
        return false;
    }
    winsize ws{};
    ws.ws_row = uint16_t(rows_);
    ws.ws_col = uint16_t(cols_);
    ::ioctl(m, TIOCSWINSZ, &ws);

    const pid_t pid = ::fork();
    if (pid < 0) {
        if (err) *err = std::string("Couldn’t start it: ") + std::strerror(errno);
        ::close(m);
        return false;
    }
    if (pid == 0) {
        // The child: its own session, the pty as its terminal and stdio, nothing else open
        ::setsid();
        const int s = ::open(slave, O_RDWR);
        if (s < 0) ::_exit(126);
        ::ioctl(s, TIOCSCTTY, 0);
        ::dup2(s, 0);
        ::dup2(s, 1);
        ::dup2(s, 2);
        if (s > 2) ::close(s);
#ifdef SYS_close_range
        if (::syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
#endif
            for (int fd = 3; fd < 4096; ++fd) ::close(fd);
        sigset_t all;
        sigemptyset(&all);
        ::sigprocmask(SIG_SETMASK, &all, nullptr);
        for (int sig : {SIGPIPE, SIGCHLD, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGTSTP, SIGTTIN, SIGTTOU}) ::signal(sig, SIG_DFL);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) (void)!::chdir("/");
        ::execve(path.c_str(), cargv.data(), cenv.data());
        ::_exit(127);
    }
    pid_ = pid;
    master_ = m;
    ::fcntl(master_, F_SETFL, ::fcntl(master_, F_GETFL) | O_NONBLOCK);

    // The screen
    d_->vt = vterm_new(rows_, cols_);
    vterm_set_utf8(d_->vt, 1);
    vterm_output_set_callback(d_->vt, TerminalCallbacks::output, this);
    d_->state = vterm_obtain_state(d_->vt);
    d_->screen = vterm_obtain_screen(d_->vt);
    vterm_screen_set_callbacks(d_->screen, &kScreenCallbacks, this);
    vterm_screen_enable_altscreen(d_->screen, 1);
    vterm_screen_enable_reflow(d_->screen, true);
    vterm_screen_set_damage_merge(d_->screen, VTERM_DAMAGE_SCROLL);
    vterm_screen_reset(d_->screen, 1);

    // The reader
    if (::pipe2(stopPipe_, O_CLOEXEC) != 0) stopPipe_[0] = stopPipe_[1] = -1;
    reader_ = std::thread([sh = sh_, fd = master_, stop = stopPipe_[0], wake = wake_] {
        std::string buf(65536, '\0');
        while (true) {
            pollfd p[2] = {{fd, POLLIN, 0}, {stop, POLLIN, 0}};
            const int r = ::poll(p, stop >= 0 ? 2 : 1, -1);
            if (r < 0) { if (errno == EINTR) continue; break; }
            if (stop >= 0 && (p[1].revents & POLLIN)) return;
            if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                const ssize_t n = ::read(fd, buf.data(), buf.size());
                if (n > 0) {
                    size_t pending;
                    {
                        std::lock_guard lk(sh->mu);
                        sh->in.append(buf.data(), size_t(n));
                        pending = sh->in.size();
                    }
                    if (wake) wake();
                    // A flood (yes, cat of a big file): let the window catch up
                    if (pending > (4u << 20)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
                break;  // EOF / EIO: the program and everything on the pty are gone
            }
        }
        {
            std::lock_guard lk(sh->mu);
            sh->eof = true;
        }
        if (wake) wake();
    });
    return true;
}

void Terminal::sendWhenQuiet(const std::string &bytes) {
    if (held_.empty()) heldSince_ = std::chrono::steady_clock::now();
    held_ += bytes;
    sendHeld();
}

void Terminal::sendHeld() {
    if (held_.empty() || exited_) { held_.clear(); return; }
    using namespace std::chrono;
    const auto now = steady_clock::now();
    if ((heard_ && now - lastIn_ >= milliseconds(150)) || now - heldSince_ >= seconds(3)) {
        std::string b;
        b.swap(held_);
        send(b);
        return;
    }
    // look again in a moment (nothing else may wake the window: the program is quiet)
    if (wake_) std::thread([w = wake_] { std::this_thread::sleep_for(std::chrono::milliseconds(160)); w(); }).detach();
}

void Terminal::write(const char *s, size_t n) {
    out_.append(s, n);
    flush();
}

void Terminal::flush() {
    while (!out_.empty() && master_ >= 0) {
        const ssize_t w = ::write(master_, out_.data(), out_.size());
        if (w > 0) out_.erase(0, size_t(w));
        else if (w < 0 && errno == EINTR) continue;
        else break;  // full (EAGAIN): the rest at the next pump
    }
}

void Terminal::send(const std::string &bytes) {
    if (bytes.empty() || !d_->vt) return;
    viewOffset_ = 0;
    write(bytes.data(), bytes.size());
}

void Terminal::queue(const std::string &bytes) {
    {
        std::lock_guard lk(sh_->mu);
        sh_->queued += bytes;
    }
    if (wake_) wake_();
}

void Terminal::queuePaste(const std::string &text) {
    {
        std::lock_guard lk(sh_->mu);
        sh_->pasted += text;
    }
    if (wake_) wake_();
}

void Terminal::paste(const std::string &text) {
    if (!d_->vt || text.empty()) return;
    viewOffset_ = 0;
    // Line ends as Enter sends them; bracketed when the program asked (libvterm adds the marks)
    std::string t;
    t.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
        t += text[i] == '\n' ? '\r' : text[i];
    }
    vterm_keyboard_start_paste(d_->vt);
    for (size_t i = 0; i < t.size();) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        const size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        vterm_keyboard_unichar(d_->vt, firstCodepoint(t.substr(i, n)), VTERM_MOD_NONE);
        i += n;
    }
    vterm_keyboard_end_paste(d_->vt);
    lineTyped_ = true;
}

bool Terminal::pump() {
    if (!d_->vt) return false;
    std::string in, queued, pasted;
    bool eof;
    {
        std::lock_guard lk(sh_->mu);
        in.swap(sh_->in);
        queued.swap(sh_->queued);
        pasted.swap(sh_->pasted);
        eof = sh_->eof;
    }
    if (!queued.empty()) send(queued);
    if (!pasted.empty() && !exited_) paste(pasted);
    flush();
    if (!in.empty()) {
        vterm_input_write(d_->vt, in.data(), in.size());
        vterm_screen_flush_damage(d_->screen);
        heard_ = true;
        lastIn_ = std::chrono::steady_clock::now();
    }
    sendHeld();
    if (eof && !exited_ && pid_ > 0) {
        int st = 0;
        if (::waitpid(pid_, &st, WNOHANG) == pid_) {
            exited_ = true;
            status_ = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
            d_->damaged = true;
        } else if (wake_) {
            wake_();  // the pty closed a moment before the exit: look again
        }
    }
    const bool changed = d_->damaged;
    d_->damaged = false;
    return changed;
}

void Terminal::resize(int rows, int cols) {
    rows = std::max(2, rows);
    cols = std::max(10, cols);
    if (rows == rows_ && cols == cols_) return;
    rows_ = rows;
    cols_ = cols;
    if (d_->vt) {
        vterm_set_size(d_->vt, rows_, cols_);
        vterm_screen_flush_damage(d_->screen);
    }
    if (master_ >= 0) {
        winsize ws{};
        ws.ws_row = uint16_t(rows_);
        ws.ws_col = uint16_t(cols_);
        ::ioctl(master_, TIOCSWINSZ, &ws);
    }
    selOn_ = false;
}

// ── Input ──

bool Terminal::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (!d_->vt) return false;
    const bool shift = mods & kShift, ctrl = mods & kCtrl;
    // The terminal's own: copy, paste, the scrollback
    if (ctrl && shift && (sym == XKB_KEY_C || sym == XKB_KEY_c)) {
        if (selOn_ && copy) copy(selectionText());
        return true;
    }
    if (ctrl && shift && (sym == XKB_KEY_V || sym == XKB_KEY_v)) {
        if (pasteRequest) pasteRequest();
        return true;
    }
    if (shift && !ctrl && !d_->altscreen) {
        const int page = std::max(1, rows_ - 1);
        switch (sym) {
        case XKB_KEY_Page_Up: viewOffset_ = std::min<int>(viewOffset_ + page, int(d_->sb.size())); d_->damaged = true; return true;
        case XKB_KEY_Page_Down: viewOffset_ = std::max(0, viewOffset_ - page); d_->damaged = true; return true;
        case XKB_KEY_Home: viewOffset_ = int(d_->sb.size()); d_->damaged = true; return true;
        case XKB_KEY_End: viewOffset_ = 0; d_->damaged = true; return true;
        default: break;
        }
    }
    if (exited_) return true;
    VTermKey k = VTERM_KEY_NONE;
    switch (sym) {
    case XKB_KEY_Return: k = VTERM_KEY_ENTER; break;
    case XKB_KEY_KP_Enter: k = VTERM_KEY_KP_ENTER; break;
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: k = VTERM_KEY_TAB; break;
    case XKB_KEY_BackSpace: k = VTERM_KEY_BACKSPACE; break;
    case XKB_KEY_Escape: k = VTERM_KEY_ESCAPE; break;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: k = VTERM_KEY_UP; break;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: k = VTERM_KEY_DOWN; break;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: k = VTERM_KEY_LEFT; break;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: k = VTERM_KEY_RIGHT; break;
    case XKB_KEY_Insert: case XKB_KEY_KP_Insert: k = VTERM_KEY_INS; break;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: k = VTERM_KEY_DEL; break;
    case XKB_KEY_Home: case XKB_KEY_KP_Home: k = VTERM_KEY_HOME; break;
    case XKB_KEY_End: case XKB_KEY_KP_End: k = VTERM_KEY_END; break;
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: k = VTERM_KEY_PAGEUP; break;
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: k = VTERM_KEY_PAGEDOWN; break;
    default:
        if (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35) k = VTermKey(VTERM_KEY_FUNCTION(int(sym - XKB_KEY_F1) + 1));
        break;
    }
    viewOffset_ = 0;
    selOn_ = false;
    if (k != VTERM_KEY_NONE) {
        // Tab with Shift is ISO_Left_Tab: libvterm sends CSI Z for Shift+Tab
        vterm_keyboard_key(d_->vt, k, vmod(mods));
        if (k == VTERM_KEY_ENTER || k == VTERM_KEY_KP_ENTER) lineTyped_ = false;
        else if (k == VTERM_KEY_BACKSPACE || k == VTERM_KEY_TAB) lineTyped_ = true;
        flush();
        return true;
    }
    // A character: Ctrl/Alt with it are libvterm's (Ctrl+C is ^C)
    uint32_t cp = 0;
    if (ctrl || (mods & kAlt)) {
        // xkb gives control characters for Ctrl+letter: the letter itself, for libvterm
        if (sym >= 0x20 && sym < 0x7f) cp = sym;
        else if (!utf8.empty()) cp = firstCodepoint(utf8);
        if (cp >= 'A' && cp <= 'Z' && ctrl && !shift) cp = cp - 'A' + 'a';
    } else if (!utf8.empty()) {
        cp = firstCodepoint(utf8);
        if (cp < 0x20 || cp == 0x7f) return false;
    }
    if (!cp) return false;
    // Shift is already in the character; libvterm only wants it with Ctrl/Alt
    vterm_keyboard_unichar(d_->vt, cp, vmod(mods & (ctrl || (mods & kAlt) ? ~0u : ~kShift)));
    if (ctrl && (cp == 'c' || cp == 'u' || cp == 'd')) lineTyped_ = false;
    else if (!ctrl) lineTyped_ = true;
    flush();
    return true;
}

void Terminal::wheel(float lines, uint32_t mods) {
    if (!d_->vt) return;
    wheelAcc_ += lines;
    const int n = int(wheelAcc_);
    if (n == 0) return;
    wheelAcc_ -= float(n);
    if (d_->mouseMode != VTERM_PROP_MOUSE_NONE && !(mods & kShift)) {
        for (int i = 0; i < std::abs(n); ++i) vterm_mouse_button(d_->vt, n < 0 ? 4 : 5, true, vmod(mods));
        flush();
        return;
    }
    if (d_->altscreen) {
        for (int i = 0; i < std::abs(n); ++i) vterm_keyboard_key(d_->vt, n < 0 ? VTERM_KEY_UP : VTERM_KEY_DOWN, VTERM_MOD_NONE);
        flush();
        return;
    }
    viewOffset_ = std::clamp(viewOffset_ - n, 0, int(d_->sb.size()));
    d_->damaged = true;
}

std::pair<int, int> Terminal::cellAt(float x, float y) const {
    const int col = std::clamp(int((x - 6.f) / cellW_), 0, cols_ - 1);
    const int row = std::clamp(int((y - 4.f) / cellH_), 0, rows_ - 1);
    return {row - viewOffset_, col};
}

void Terminal::press(float x, float y, uint32_t button, uint32_t mods) {
    if (!d_->vt) return;
    const auto [line, col] = cellAt(x, y);
    // A program that takes the mouse gets it (Shift: select anyway, as xterm)
    if (d_->mouseMode != VTERM_PROP_MOUSE_NONE && !(mods & kShift) && line >= 0) {
        vterm_mouse_move(d_->vt, line, col, vmod(mods));
        vterm_mouse_button(d_->vt, button == 0x110 ? 1 : button == 0x111 ? 3 : 2, true, vmod(mods));
        flush();
        return;
    }
    if (button != 0x110) return;
    const uint64_t t = nowMs();
    if (t - lastClickMs_ < 400 && line == lastClickLine_ && col == lastClickCol_) {
        wordAt(line, col);
        lastClickMs_ = 0;
        return;
    }
    lastClickMs_ = t;
    lastClickLine_ = line;
    lastClickCol_ = col;
    selecting_ = true;
    selOn_ = false;
    selAL = selBL = line;
    selAC = selBC = col;
    d_->damaged = true;
}

void Terminal::drag(float x, float y) {
    if (!d_->vt) return;
    if (d_->mouseMode >= VTERM_PROP_MOUSE_DRAG && !selecting_) {
        const auto [line, col] = cellAt(x, y);
        if (line >= 0) { vterm_mouse_move(d_->vt, line, col, VTERM_MOD_NONE); flush(); }
        return;
    }
    if (!selecting_) return;
    // Past the top or the bottom: the scrollback follows
    if (y < 0.f && viewOffset_ < int(d_->sb.size())) ++viewOffset_;
    else if (y > box_.h && viewOffset_ > 0) --viewOffset_;
    const auto [line, col] = cellAt(x, y);
    selBL = line;
    selBC = col;
    selOn_ = selAL != selBL || selAC != selBC;
    d_->damaged = true;
}

void Terminal::release(float x, float y, uint32_t button) {
    if (!d_->vt) return;
    if (d_->mouseMode != VTERM_PROP_MOUSE_NONE && !selecting_) {
        const auto [line, col] = cellAt(x, y);
        if (line >= 0) {
            vterm_mouse_move(d_->vt, line, col, VTERM_MOD_NONE);
            vterm_mouse_button(d_->vt, button == 0x110 ? 1 : button == 0x111 ? 3 : 2, false, VTERM_MOD_NONE);
            flush();
        }
        return;
    }
    selecting_ = false;
}

void Terminal::wordAt(int line, int col) {
    auto cp = [&](int c) { return d_->cell(line, c).chars[0]; };
    if (!wordChar(cp(col))) return;
    int a = col, b = col;
    while (a > 0 && wordChar(cp(a - 1))) --a;
    while (b + 1 < cols_ && wordChar(cp(b + 1))) ++b;
    selAL = selBL = line;
    selAC = a;
    selBC = b;
    selOn_ = true;
    selecting_ = false;
    d_->damaged = true;
}

std::string Terminal::selectionText() const {
    if (!selOn_ || !d_->vt) return {};
    int al = selAL, ac = selAC, bl = selBL, bc = selBC;
    if (bl < al || (bl == al && bc < ac)) { std::swap(al, bl); std::swap(ac, bc); }
    std::string out;
    for (int line = al; line <= bl; ++line) {
        const int c0 = line == al ? ac : 0, c1 = line == bl ? bc : cols_ - 1;
        std::string row;
        for (int c = c0; c <= c1; ++c) {
            const VTermScreenCell cell = d_->cell(line, c);
            if (cell.width == 0 && c > c0) continue;  // the second half of a wide character
            if (cell.chars[0] == 0) { row += ' '; continue; }
            for (int k = 0; k < VTERM_MAX_CHARS_PER_CELL && cell.chars[k]; ++k) appendUtf8(row, cell.chars[k]);
        }
        while (!row.empty() && row.back() == ' ') row.pop_back();
        out += row;
        if (line < bl) out += '\n';
    }
    return out;
}

std::string Terminal::lineText(int line) const {
    if (!d_->vt || line >= rows_) return {};
    std::string row;
    for (int c = 0; c < cols_; ++c) {
        const VTermScreenCell cell = d_->cell(line, c);
        if (cell.width == 0) continue;
        if (cell.chars[0] == 0) { row += ' '; continue; }
        for (int k = 0; k < VTERM_MAX_CHARS_PER_CELL && cell.chars[k]; ++k) appendUtf8(row, cell.chars[k]);
    }
    while (!row.empty() && row.back() == ' ') row.pop_back();
    return row;
}

int Terminal::scrollbackLines() const { return int(d_->sb.size()); }

// ── The shell's state ──

std::string Terminal::cwd() const {
    if (pid_ <= 0 || exited_) return {};
    pid_t fg = master_ >= 0 ? ::tcgetpgrp(master_) : -1;
    if (fg <= 0) fg = pid_;
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(fg) + "/cwd";
    ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) n = ::readlink(("/proc/" + std::to_string(pid_) + "/cwd").c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

bool Terminal::busy() const {
    if (pid_ <= 0 || exited_ || master_ < 0) return false;
    const pid_t fg = ::tcgetpgrp(master_);
    return fg > 0 && fg != pid_;
}

// ── Drawing ──

void Terminal::draw(Ui &ui, const std::string &id, Box b, bool focused) {
    const auto &P = ui.pal();
    auto *d = d_.get();
    box_ = b;
    // The faces and the cell, once per size
    if (!d->regular || d->fontSize != fontSize_) {
        auto &g = ui.gpu();
        d->regular = g.face("monospace", SkFontStyle::Normal());
        d->bold = g.face("monospace", SkFontStyle::Bold());
        d->italic = g.face("monospace", SkFontStyle::Italic());
        d->boldItalic = g.face("monospace", SkFontStyle::BoldItalic());
        d->fontSize = fontSize_;
        SkFont f(d->regular, fontSize_);
        SkFontMetrics fm{};
        f.getMetrics(&fm);
        cellW_ = std::max(4.f, f.measureText("M", 1, SkTextEncoding::kUTF8));
        cellH_ = std::ceil((fm.fDescent - fm.fAscent + fm.fLeading) * 1.08f);
        d->ascent = -fm.fAscent + std::floor((cellH_ - (fm.fDescent - fm.fAscent)) / 2.f);
    }
    const float padX = 6.f, padY = 4.f;
    resize(int((b.h - padY * 2.f) / cellH_), int((b.w - padX * 2.f) / cellW_));
    ui.hit(id, b, 0, kDrag | kWheel | kNoHover);
    if (ui.access()) {
        Access a;
        a.role = Role::Terminal;
        a.name = "Terminal";  // what is in it isn't told
        a.states = kAccFocusable | (focused ? kAccFocused : 0u);
        ui.describe(id, b, std::move(a));
    }
    if (!d->vt) return;
    // The palette and the default colours: again only when the theme changes
    const uint32_t themeKey = (P.dark ? 1u : 0u) | (uint32_t(P.colorOnSurface.r * 255.f) << 8) | (uint32_t(P.colorOnSurface.g * 255.f) << 16) |
                              (uint32_t(P.colorOnSurface.b * 255.f) << 24);
    if (d->themeKey != themeKey) {
        d->themeKey = themeKey;
        d->dark = P.dark;
        const auto &pal = P.dark ? kDark16 : kLight16;
        for (int i = 0; i < 16; ++i) {
            VTermColor c;
            vterm_color_rgb(&c, pal[i][0], pal[i][1], pal[i][2]);
            vterm_state_set_palette_color(d->state, i, &c);
        }
        VTermColor fg, bg;
        auto u8 = [](float v) { return uint8_t(std::clamp(v, 0.f, 1.f) * 255.f + 0.5f); };
        vterm_color_rgb(&fg, u8(P.colorOnSurface.r), u8(P.colorOnSurface.g), u8(P.colorOnSurface.b));
        vterm_color_rgb(&bg, 0, 0, 0);
        vterm_state_set_default_colors(d->state, &fg, &bg);
    }

    SkCanvas *cv = ui.canvas();
    cv->save();
    cv->clipRect(b.sk());
    const Rgba selColor = fade(P.primary, 0.35f);
    int al = selAL, ac = selAC, bl = selBL, bc = selBC;
    if (bl < al || (bl == al && bc < ac)) { std::swap(al, bl); std::swap(ac, bc); }
    auto selected = [&](int line, int col) {
        if (!selOn_) return false;
        if (line < al || line > bl) return false;
        if (line == al && col < ac) return false;
        if (line == bl && col > bc) return false;
        return true;
    };
    auto rgb = [&](VTermColor c) -> SkColor4f {
        vterm_screen_convert_color_to_rgb(d->screen, &c);
        return {c.rgb.red / 255.f, c.rgb.green / 255.f, c.rgb.blue / 255.f, 1.f};
    };
    const SkColor4f defFg = sk(P.colorOnSurface);
    SkPaint paint;
    paint.setAntiAlias(true);

    for (int r = 0; r < rows_; ++r) {
        const int line = r - viewOffset_;
        const float y = b.y + padY + float(r) * cellH_;
        // backgrounds and selection, then the text
        for (int c = 0; c < cols_;) {
            VTermScreenCell cell = d->cell(line, c);
            const int w = std::max(1, int(cell.width));
            const bool rev = cell.attrs.reverse;
            const bool defBg = rev ? VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) : VTERM_COLOR_IS_DEFAULT_BG(&cell.bg);
            const float x = b.x + padX + float(c) * cellW_;
            if (rev) {
                paint.setColor4f(VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) ? defFg : rgb(cell.fg));
                cv->drawRect(SkRect::MakeXYWH(x, y, cellW_ * float(w), cellH_), paint);
            } else if (!defBg) {
                paint.setColor4f(rgb(cell.bg));
                cv->drawRect(SkRect::MakeXYWH(x, y, cellW_ * float(w), cellH_), paint);
            }
            if (selected(line, c)) {
                paint.setColor4f(sk(selColor));
                cv->drawRect(SkRect::MakeXYWH(x, y, cellW_ * float(w), cellH_), paint);
            }
            c += w;
        }
        for (int c = 0; c < cols_;) {
            VTermScreenCell cell = d->cell(line, c);
            const int w = std::max(1, int(cell.width));
            const float x = b.x + padX + float(c) * cellW_;
            const uint32_t ch = cell.chars[0];
            if (ch != 0 && ch != ' ' && !cell.attrs.conceal) {
                const bool rev = cell.attrs.reverse;
                SkColor4f col = rev ? (VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) ? sk(P.surfaceContainerLowest) : rgb(cell.bg))
                                    : (VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) ? defFg : rgb(cell.fg));
                // Bold in the first 8 colours shows brighter, as most terminals do
                if (cell.attrs.bold && !rev && VTERM_COLOR_IS_INDEXED(&cell.fg) && cell.fg.indexed.idx < 8) {
                    VTermColor br;
                    vterm_color_indexed(&br, uint8_t(cell.fg.indexed.idx + 8));
                    col = rgb(br);
                }
                paint.setColor4f(col);
                const sk_sp<SkTypeface> &face = cell.attrs.bold ? (cell.attrs.italic ? d->boldItalic : d->bold)
                                                                : (cell.attrs.italic ? d->italic : d->regular);
                SkFont f(face, fontSize_);
                f.setSubpixel(true);
                f.setEdging(SkFont::Edging::kAntiAlias);
                std::string text;
                for (int k = 0; k < VTERM_MAX_CHARS_PER_CELL && cell.chars[k]; ++k) appendUtf8(text, cell.chars[k]);
                const SkGlyphID gid = f.unicharToGlyph(SkUnichar(ch));
                if (gid != 0 && cell.chars[1] == 0) {
                    cv->drawSimpleText(&gid, sizeof gid, SkTextEncoding::kGlyphID, x, y + d->ascent, f, paint);
                } else {
                    // Not in the monospace font (CJK, emoji, combining marks): the system's fallback
                    auto shaped = ui.gpu().shapeText(text, f);
                    if (shaped.blob) {
                        // centred in its cells, never wider than them
                        const float room = cellW_ * float(w);
                        cv->save();
                        float sx = x;
                        if (shaped.advance > room && shaped.advance > 0.f) {
                            const float k = room / shaped.advance;
                            cv->translate(x, y + d->ascent);
                            cv->scale(k, k);
                            cv->drawTextBlob(shaped.blob, 0, 0, paint);
                        } else {
                            sx = x + (room - shaped.advance) / 2.f;
                            cv->drawTextBlob(shaped.blob, sx, y + d->ascent, paint);
                        }
                        cv->restore();
                    }
                }
            }
            if (cell.attrs.underline || cell.attrs.strike) {
                const bool rev = cell.attrs.reverse;
                paint.setColor4f(rev ? sk(P.surfaceContainerLowest) : (VTERM_COLOR_IS_DEFAULT_FG(&cell.fg) ? defFg : rgb(cell.fg)));
                if (cell.attrs.underline)
                    cv->drawRect(SkRect::MakeXYWH(x, y + d->ascent + 2.f, cellW_ * float(w), 1.f), paint);
                if (cell.attrs.strike)
                    cv->drawRect(SkRect::MakeXYWH(x, y + cellH_ * 0.55f, cellW_ * float(w), 1.f), paint);
            }
            c += w;
        }
    }

    // The cursor: on the screen (not while scrolled back), filled when focused
    if (d->cursorVisible && viewOffset_ == 0 && !exited_) {
        const float x = b.x + padX + float(d->cursor.col) * cellW_;
        const float y = b.y + padY + float(d->cursor.row) * cellH_;
        paint.setColor4f(sk(focused ? P.primary : fade(P.colorOnSurface, 0.55f)));
        if (d->cursorShape == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
            cv->drawRect(SkRect::MakeXYWH(x, y, 2.f, cellH_), paint);
        } else if (d->cursorShape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
            cv->drawRect(SkRect::MakeXYWH(x, y + cellH_ - 2.f, cellW_, 2.f), paint);
        } else if (focused) {
            cv->drawRect(SkRect::MakeXYWH(x, y, cellW_, cellH_), paint);
            const VTermScreenCell cell = d->cell(d->cursor.row, d->cursor.col);
            if (cell.chars[0] && cell.chars[0] != ' ') {
                SkFont f(cell.attrs.bold ? d->bold : d->regular, fontSize_);
                const SkGlyphID gid = f.unicharToGlyph(SkUnichar(cell.chars[0]));
                SkPaint tp;
                tp.setAntiAlias(true);
                tp.setColor4f(sk(P.colorOnPrimary));
                if (gid) cv->drawSimpleText(&gid, sizeof gid, SkTextEncoding::kGlyphID, x, y + d->ascent, f, tp);
            }
        } else {
            SkPaint st = paint;
            st.setStyle(SkPaint::kStroke_Style);
            st.setStrokeWidth(1.f);
            cv->drawRect(SkRect::MakeXYWH(x + 0.5f, y + 0.5f, cellW_ - 1.f, cellH_ - 1.f), st);
        }
    }
    // Scrolled back: how far, at the top right
    if (viewOffset_ > 0) {
        const std::string s = "↑ " + std::to_string(viewOffset_) + " lines · Shift+End";
        const float tw = 12.f + float(s.size()) * 6.5f;
        const Box pill{b.right() - tw - 14.f, b.y + 8.f, tw, 22.f};
        fill(ui, pill, 11.f, fade(P.inverseSurface, 0.85f));
        text(ui, s, pill.cx(), pill.y + 15.f, type::labelMedium, P.inverseOnSurface, Align::Center);
    }
    cv->restore();
}

}  // namespace stillwater::ui::kit
