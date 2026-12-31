// window_buttons: where windows have their minimize, maximize and close buttons, said three times:
//   ours    TelemetryService.conf [WindowButtons] layout (util/window_buttons.hpp): every titlebar we draw;
//   GNOME   org.gnome.desktop.wm.preferences button-layout: GTK apps, browsers and others that draw their own titlebar;
//   KDE     kwinrc [org.kde.kdecoration2] ButtonsOnLeft / ButtonsOnRight, where there is a KDE.
// A change in one goes into the other two, whoever made it (Settings, GNOME's Tweaks, KDE's System Settings, a terminal). What
// theirs say beyond the three buttons (a menu, keep above) stays as it was.
//
// What each said when last looked at is in $XDG_STATE_HOME/stillwater/window-buttons, so a change made while this wasn't
// running is seen too. The very first time theirs is taken over only if it says something: GNOME as shipped has a close button
// and nothing else, which would take two buttons away from everybody; and nothing of theirs is written before somebody chose.
//
// State: {"layout": ":minimize,maximize,close", "gnome": "appmenu:close", "kde": "MS|HIAX"}.
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include "util/account.hpp"
#include "util/window_buttons.hpp"

#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <optional>
#include <spawn.h>
#include <unistd.h>

extern char **environ;

namespace settingsd {
namespace {

namespace wb = stillwater::winbuttons;

constexpr const char *kSchema = "org.gnome.desktop.wm.preferences", *kKey = "button-layout";
constexpr const char *kDconf = "/org/gnome/desktop/wm/preferences/button-layout";
constexpr const char *kOurs = "WindowButtons/layout";
constexpr const char *kKdeLeft = "org.kde.kdecoration2/ButtonsOnLeft", *kKdeRight = "org.kde.kdecoration2/ButtonsOnRight";

std::string unquoted(std::string s) {
    s = trim(s);
    if (s.size() >= 2 && (s.front() == '\'' || s.front() == '"') && s.back() == s.front()) s = s.substr(1, s.size() - 2);
    return s;
}

class WindowButtons : public Service {
public:
    explicit WindowButtons(Daemon &d) : Service(d) {}
    ~WindowButtons() override { stop(); }
    const char *name() const override { return "windowButtons"; }

    void start() override {
        load();
        d_.store.add("kwin", configHome() + "/kwinrc", ConfFile::Ini);
        d_.store.listen([this](const std::string &dom, const std::string &key, const std::string *) {
            if (dom == "telemetry" && key == kOurs) soon(pushTimer_, [this] { push(); });
            else if (dom == "kwin" && (key == kKdeLeft || key == kKdeRight)) soon(kdeTimer_, [this] { kdeSeen(); });
        });
        if (!findExecutable("gsettings").empty() && d_.session && *d_.session) {
            d_.session->onSignal(nullptr, nullptr, "ca.desrt.dconf.Writer", "Notify", [this](sd_bus_message *m) {
                const char *prefix = nullptr;
                if (sd_bus_message_read(m, "s", &prefix) < 0 || !prefix) return;
                // The key itself, or a folder above it (then the names under it follow; asking again costs little).
                if (std::string_view(kDconf).starts_with(prefix)) soon(gnomeTimer_, [this] { askGnome(); });
            });
            askGnome();
        }
        kdeSeen();
    }

    void stop() override {
        for (uint64_t *t : {&pushTimer_, &kdeTimer_, &gnomeTimer_}) d_.loop.cancel(*t), *t = 0;
        hangUp();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().str("layout", wb::text(ours())).str("gnome", gnome_.value_or("")).str("kde", kdeLine()).endObj();
        return j.done();
    }

private:
    wb::Layout ours() const { return wb::parse(d_.store.get("telemetry", kOurs, "")); }
    bool chosen() const { return d_.store.get("telemetry", kOurs) != nullptr; }

    template <class F>
    void soon(uint64_t &timer, F fn) {
        d_.loop.cancel(timer);
        timer = d_.loop.timer(120, [&timer, fn] { timer = 0, fn(); });
    }

    // ── What they say ──

    void askGnome() {
        hangUp();
        int p[2];
        if (::pipe2(p, O_CLOEXEC) != 0) return;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, p[1], 1);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        sigset_t none;
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&at, &none);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK);
        const char *const argv[] = {"timeout", "5", "gsettings", "get", kSchema, kKey, nullptr};
        pid_t pid = -1;  // reaped by the loop
        const bool ok = posix_spawnp(&pid, argv[0], &fa, &at, const_cast<char *const *>(argv), environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        ::close(p[1]);
        if (!ok) return void(::close(p[0]));
        answer_.clear();
        pipe_ = p[0];
        watch_ = d_.loop.watch(pipe_, POLLIN, [this](short) {
            char buf[512];
            const ssize_t n = ::read(pipe_, buf, sizeof buf);
            if (n > 0 && answer_.size() < 4096) return void(answer_.append(buf, size_t(n)));
            hangUp();
            if (const std::string v = trim(answer_); !v.empty()) gnomeSeen(unquoted(v));
        });
    }
    void hangUp() {
        if (watch_ >= 0) d_.loop.unwatch(watch_), watch_ = -1;
        if (pipe_ >= 0) ::close(pipe_), pipe_ = -1;
    }

    void gnomeSeen(const std::string &v) {
        gnome_ = v;
        if (seenGnome_ == v) return;
        const bool first = !seenGnome_;
        seenGnome_ = v;
        save();
        changed();
        if (first && chosen()) push();
        else if (!first || !wb::gnomeStock(v)) take(wb::fromGnome(v));
    }

    bool kdeSays() const { return d_.store.get("kwin", kKdeLeft) || d_.store.get("kwin", kKdeRight); }
    wb::Kde kde() const {
        const wb::Kde stock = wb::kdeStock();
        return {d_.store.get("kwin", kKdeLeft, stock.left), d_.store.get("kwin", kKdeRight, stock.right)};
    }
    std::string kdeLine() const { return kde().left + "|" + kde().right; }

    void kdeSeen() {
        const std::string v = kdeLine();
        if (seenKde_ == v) return;
        const bool first = !seenKde_;
        seenKde_ = v;
        save();
        changed();
        if (first && chosen()) push();
        else if (!first || kdeSays()) take(wb::fromKde(kde().left, kde().right));
    }

    void take(const wb::Layout &l) {
        if (l == ours()) return;
        std::string err;
        if (!d_.store.set("telemetry", kOurs, "\"" + wb::text(l) + "\"", &err)) std::fprintf(stderr, "settingsd: window buttons: %s\n", err.c_str());
    }

    // ── Ours, said to them ──

    void push() {
        const wb::Layout l = ours();
        if (gnome_ && wb::fromGnome(*gnome_) != l) {
            gnome_ = seenGnome_ = wb::toGnome(l, *gnome_);
            save();  // before it is written: its echo is nobody's change
            spawn({"gsettings", "set", kSchema, kKey, *gnome_});
        }
        if (wb::fromKde(kde().left, kde().right) != l && (exists(configHome() + "/kwinrc") || !findExecutable("kwin_wayland").empty())) {
            const wb::Kde k = wb::toKde(l, kde());
            seenKde_ = k.left + "|" + k.right;
            save();
            std::string err;
            if (!d_.store.setMany("kwin", {{kKdeLeft, k.left}, {kKdeRight, k.right}}, &err))
                std::fprintf(stderr, "settingsd: window buttons: %s\n", err.c_str());
        }
        changed();
    }

    std::string statePath() const {
        const std::string h = stillwater::account::stateHome();
        return h.empty() ? std::string() : h + "/stillwater/window-buttons";
    }
    void load() {
        std::string text;
        if (!readFile(statePath(), text)) return;
        for (const std::string &l : splitOn(text, '\n')) {
            if (l.rfind("gnome=", 0) == 0) seenGnome_ = l.substr(6);
            else if (l.rfind("kde=", 0) == 0) seenKde_ = l.substr(4);
        }
    }
    void save() const {
        const std::string p = statePath();
        if (p.empty()) return;
        std::string text;
        if (seenGnome_) text += "gnome=" + *seenGnome_ + "\n";
        if (seenKde_) text += "kde=" + *seenKde_ + "\n";
        mkdirs(dirName(p));
        writeAtomic(p, text);
    }

    std::optional<std::string> gnome_;               // as it is now; none: no such setting here
    std::optional<std::string> seenGnome_, seenKde_;  // when last looked at, or as we wrote it
    std::string answer_;
    int pipe_ = -1, watch_ = -1;
    uint64_t pushTimer_ = 0, kdeTimer_ = 0, gnomeTimer_ = 0;
};

}  // namespace

std::unique_ptr<Service> makeWindowButtons(Daemon &d) { return std::make_unique<WindowButtons>(d); }

}  // namespace settingsd
