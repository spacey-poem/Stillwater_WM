#include "installer.hpp"

#include "reach.hpp"
#include "wl.hpp"

#include "plugins/downloads.hpp"
#include "plugins/image.hpp"
#include "plugins/preview.hpp"
#include "plugins/signature.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "plugins/storage_client.hpp"
#include "util/i18n.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"
#include "ui/kit/ui.hpp"
#include "util/appimage.hpp"

#include "include/core/SkCanvas.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>

extern char **environ;

namespace swapp {

namespace plugins = stillwater::plugins;
namespace img = stillwater::plugins::image;
namespace kit = stillwater::ui::kit;
namespace sto = stillwater::storage;

namespace {

// One line to the interface layer's socket (myshell-wm.sock); no reply read.
bool sendWm(const std::string &line) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR"), *env = std::getenv("MYSHELL_WM_SOCKET");
    std::string path = env && *env ? (env[0] == '/' ? std::string(env) : rt && *rt ? std::string(rt) + "/" + env : "")
                       : rt && *rt ? std::string(rt) + "/myshell-wm.sock" : "";
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const std::string msg = line + "\n";
    const bool ok = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0 &&
                    ::send(fd, msg.data(), msg.size(), MSG_NOSIGNAL) == ssize_t(msg.size());
    if (ok) {
        // Until it was heard (the shell hangs up then), 2 s at most: whose line it is goes by this process, which is about to end.
        const timeval most{2, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
        ::shutdown(fd, SHUT_WR);
        for (char b[256]; ::recv(fd, b, sizeof b, 0) > 0;) {}
    }
    ::close(fd);
    return ok;
}

// The registry's id for a package's bar style (the interface layer's ext::styleIdFor).
std::string barStyleId(const std::string &pkg, const std::string &style) {
    std::string id = "ext-";
    for (char c : pkg) id += c == '.' ? '-' : c;
    return id + "-" + style;
}

constexpr float kW = 520, kH = 620, kPad = 24, kFooterH = 76, kRow = 52;

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

bool spawn(const std::vector<std::string> &argv) {
    std::vector<char *> a;
    for (const auto &s : argv) a.push_back(const_cast<char *>(s.c_str()));
    a.push_back(nullptr);
    pid_t pid = 0;
    return posix_spawnp(&pid, a[0], nullptr, nullptr, a.data(), environ) == 0;
}

// One line of what it asks for: a glyph, a title, what it means.
struct Ask {
    std::string icon, title, detail;
};

// "image/*" -> "images"; ".qoi" -> ".qoi files"; "image/png" -> "PNG images".
std::string typesInWords(const std::vector<std::string> &types) {
    std::string out;
    for (const auto &t : types) {
        std::string w;
        if (t[0] == '.') w = t + " files";
        else if (t.size() > 2 && t.compare(t.size() - 2, 2, "/*") == 0) w = t.substr(0, t.size() - 2) + (t.rfind("image", 0) == 0 ? "s" : " files");
        else {
            std::string sub = t.substr(t.find('/') + 1);
            for (char &ch : sub) ch = char(std::toupper((unsigned char)ch));
            w = sub + " " + t.substr(0, t.find('/')) + "s";
        }
        out += (out.empty() ? "" : ", ") + w;
    }
    return out;
}

class Installer {
public:
    Installer(Display &d, std::string image, bool move) : d_(d), image_(std::move(image)), move_(move) {
        stillwater::plugins::syncGlobalUiLanguage();
        stillwater::ui::loadTheme(theme_, false);  // it asks for permissions: no style
        d_.gpu().setUiFamily(theme_.font);
        read();
        WindowSpec ws;
        ws.appId = "myshell-dialog:stillwater-installer";  // a dialog: it floats
        ws.title = "Install " + (m_.name.empty() ? std::filesystem::path(image_).filename().string() : m_.name);
        ws.width = int(kW), ws.height = int(kH), ws.minWidth = 400, ws.minHeight = 420;
        wl_ = std::make_unique<Window>(d_, ws);
        wl_->changed = [this] { dirty_ = true; };
        wl_->closeRequested = [this] { done_ = true; };
        reach_ = std::make_unique<Reach>(ui_, dirty_, ws.title, Reach::Hooks{
            .button = [this](SkPoint, uint32_t b, bool down) { press(b, down); },
            .key = [this](uint32_t sym, uint32_t mods, const std::string &utf8) { d_.key(wl_.get(), sym, mods, utf8); },
            .scroll = [this](SkPoint, float, float dy) { d_.scroll(wl_.get(), 0, dy, 0, 0); },
        });
        title_ = ws.title;
        d_.motion = [this](Window *, double x, double y) {
            ui_.pointerMove(float(x), float(y));
            if (ui_.takeDirty()) dirty_ = true;
            d_.cursor(ui_.under(kit::kClick).empty() ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
        };
        d_.leave = [this](Window *) {
            ui_.pointerLeave();
            pressed_ = false;
            dirty_ = true;
        };
        d_.button = [this](Window *, uint32_t b, bool down, uint32_t) {
            if (down) reach_->pressed();
            press(b, down);
        };
        d_.scroll = [this](Window *, double, double dy, int, uint32_t) {
            scroll_ = std::clamp(scroll_ + float(dy), 0.f, maxScroll_);
            dirty_ = true;
        };
        d_.key = [this](Window *, uint32_t sym, uint32_t mods, const std::string &utf8) {
            if (reach_->key(sym, mods, utf8)) return;
            if (sym == XKB_KEY_Escape) done_ = true;
            else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && state_ == State::Review && error_.empty()) install();
            else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && state_ != State::Review) done_ = true;
            dirty_ = true;
        };
    }

    int run() {
        while (!done_) {
            if (dirty_ && wl_->ready(monoMs())) {
                reach_->window(title_, wl_->width, wl_->height, wl_->activated);
                reach_->before();
                paint();
                reach_->after(monoMs());
            }
            if (pendingInstall_) {  // after the "Installing…" frame went out
                pendingInstall_ = false;
                finishInstall();
                dirty_ = true;
                continue;
            }
            const uint64_t now = monoMs();
            int timeout = -1;
            if (dirty_ && !wl_->framePending) timeout = wl_->restUntil > now ? int(wl_->restUntil - now) : 0;
            while (wl_display_prepare_read(d_.display) != 0) wl_display_dispatch_pending(d_.display);
            wl_display_flush(d_.display);
            pollfd fds[3] = {{wl_display_get_fd(d_.display), POLLIN, 0}, {d_.repeatFd(), POLLIN, 0}, {reach_->fd(), POLLIN, 0}};
            const int r = poll(fds, 3, timeout);
            if (r > 0 && (fds[0].revents & POLLIN)) {
                if (wl_display_read_events(d_.display) < 0) return 1;
            } else {
                wl_display_cancel_read(d_.display);
            }
            if (r > 0 && (fds[0].revents & (POLLERR | POLLHUP))) return 1;
            if (wl_display_dispatch_pending(d_.display) < 0) return 1;
            if (r > 0 && (fds[1].revents & POLLIN)) d_.repeat();
            if (r > 0 && fds[2].revents) reach_->readable();
        }
        return state_ == State::Done ? 0 : 1;
    }

private:
    enum class State { Review, Installing, Done, Removed, Failed };

    void press(uint32_t b, bool down) {
        dirty_ = true;
        if (down) {
            pressed_ = true;
            ui_.press(b);
            return;
        }
        if (!pressed_) return;
        pressed_ = false;
        act(ui_.release(b));
    }

    void read() {
        img::Index idx;
        std::string text;
        if (img::kindOf(image_) == img::Kind::None) error_ = "not a package image (.swapp, .swplugin, .swlang)";
        else if (!img::readIndex(image_, idx, error_) || !img::readMember(image_, idx, "manifest.json", text, 256 * 1024, error_) ||
                 !plugins::parseManifest(text, m_, error_))
            if (error_.empty()) error_ = "its manifest can't be read";
        if (!error_.empty()) return;
        // Who made it, and whether it may take this id's place (an image already in its folder has it).
        std::string why;
        if (!img::signer(image_, idx, publisher_, error_)) return;
        switch (img::claim(m_, publisher_, why)) {
        case img::Claim::Refused: error_ = why + "."; return;
        case img::Claim::Unconfirmed: unconfirmed_ = why + ". It gets what the installed one may do, and its data. Go on only if you know where it comes from."; break;
        case img::Claim::New: break;
        }
        for (const auto &p : plugins::discover())
            if (p.manifest.id == m_.id) installedVersion_ = p.manifest.version.empty() ? "?" : p.manifest.version;
        {
            plugins::EnabledList prev;
            prev.load();
            oldClass_ = prev.pluginClass(m_.id);
            newClass_ = plugins::packageClass(m_, false);
            classTransition_ = !oldClass_.empty() && !newClass_.empty() && oldClass_ != newClass_;
        }
        publisherLine_ = publisher_.empty() ? stillwater::i18n::tr("installer.unsigned", "Not signed: nothing says who made it, or later who made an update")
                                            : stillwater::i18n::tr("installer.signed", "Signed by its author: only they can update it") + " (" +
                                                  plugins::signature::fingerprint(publisher_) + ")";
        // Confined (claim() above refused one that has a way out too).
        if (m_.permissions & plugins::kPermObserve)
            asks_.push_back({"shield", "Private", "It can see what is listed here, and has no way to send it anywhere by itself"});
        // Everything it asks for, in words.
        for (uint32_t bit = 1; bit && bit <= plugins::PermLast; bit <<= 1) {
            if (!(m_.permissions & bit)) continue;
            Ask a{plugins::permIcon(bit), plugins::permTitle(bit), plugins::permDetail(bit)};
            if (bit == plugins::PermFiles && !m_.folders.empty()) {
                std::string list;
                for (const auto &f : m_.folders) list += (list.empty() ? "" : ", ") + f.title + (f.write ? " (read and change)" : " (read)");
                a.detail = "It asks you to pick: " + list;
            }
            if (bit == plugins::PermBackground && m_.background) a.detail = plugins::backgroundLine(m_.background);
            if (bit == plugins::PermNet) {
                std::string list;
                for (const auto &r : m_.net) list += (list.empty() ? "" : ", ") + r.text;
                a.detail = list.empty() ? "No hosts listed: none" : list;
            }
            if (bit == plugins::PermSockets) {
                std::string list;
                for (const auto &e : m_.endpoints) list += (list.empty() ? "" : ", ") + plugins::endpointLabel(e);
                a.detail = list.empty() ? "None listed" : list;
            }
            asks_.push_back(std::move(a));
        }
        if (!m_.publishes.empty()) {
            std::string kinds;
            for (const auto &k : m_.publishes) kinds += (kinds.empty() ? "" : ", ") + k;
            asks_.push_back({"output", "Publishes: " + kinds, "Private plugins you allow can show it; they can't pass it on"});
        }
        for (const auto &b : m_.barStyles)
            asks_.push_back({"dock_to_bottom", "A bar style: " + (b.title.empty() ? b.id : b.title),
                             "It paints only the bar's look; the system draws what is on it"});
        for (const auto &s : m_.styles) {
            std::string text, why;
            const bool good = readStyle(s, text, why) && stillwater::ui::style::parse(text, &why);
            asks_.push_back({"palette", "A style: " + s.title, good ? "How buttons and lists look, everywhere; you are asked before it is used" : "Can't be used: " + why});
        }
        if (plugins::hasImePart(m_))
            asks_.push_back({"keyboard", "An input method", "Sees your keys and text while selected; can't send them anywhere"});
        if (bool sentence = false; plugins::hasCorrector(m_, &sentence))
            asks_.push_back({"spellcheck", sentence ? "Corrects words by the sentence they are in" : "Corrects the words you type",
                             "Sees them only in its own language; can't save or send them"});
        if (plugins::hasSpatial(m_))
            asks_.push_back({"volume_up", "A spatial sound engine", "Hears what your apps play, if you choose it in Settings; can't save or send it"});
        for (const auto &d : m_.downloads) {
            using stillwater::i18n::tr;
            auto with = [](std::string t, const char *name, const std::string &v) {
                if (const size_t at = t.find(name); at != std::string::npos) t.replace(at, std::strlen(name), v);
                return t;
            };
            char size[32];
            std::snprintf(size, sizeof size, "%.1f MB", double(plugins::downloadBytes(d)) / (1024 * 1024));
            asks_.push_back({"download", with(tr("installer.download", "May use a download: {name}"), "{name}", d.title),
                             with(with(tr("installer.download.desc", "If you ask for it: {size} from {host}"), "{size}", size), "{host}", plugins::downloadHost(d))});
        }
        if (!m_.appPart.empty()) {
            const sto::State s = sto::state();
            asks_.push_back({"lock", "Its own encrypted storage",
                             s == sto::State::Missing ? "Encryption isn't set up on this computer yet: its storage waits for it"
                                                      : "Opens when you sign in; no other app can read it"});
        }
        // Its helpers: on unless the person turns one off here. Kept on in a reinstall or update if they were.
        plugins::EnabledList list;
        list.load();
        for (const auto &a : m_.fileActions)
            actionOn_.push_back(!list.enabled(m_.id) || list.fileActionOn(m_.id, a.id) || installedVersion_.empty());
    }

    // A style's file, straight from the image.
    bool readStyle(const plugins::StyleDecl &s, std::string &text, std::string &why) const {
        img::Index idx;
        return img::readIndex(image_, idx, why) && img::readMember(image_, idx, s.file, text, plugins::kMaxStyleBytes, why);
    }

    void install() {
        state_ = State::Installing;
        pendingInstall_ = true;  // the next loop turn, once "Installing…" is on screen
    }

    void finishInstall() {
        std::string err, replaced;
        const std::string at = img::install(image_, move_, err, &replaced);
        if (at.empty()) {
            state_ = State::Failed;
            error_ = err;
            return;
        }
        // On, with what the review showed: the consent Settings would ask for, given here.
        if (classTransition_) {
            std::error_code ec;
            std::filesystem::remove_all(plugins::dataDir(m_.id) + "/storage", ec);
        }
        plugins::EnabledList on;
        on.load();
        if (!newClass_.empty()) on.setPluginClass(m_.id, newClass_);
        on.enable(m_, m_.permissions);
        std::vector<std::string> acts;  // its Files menu entries the person left on
        for (size_t i = 0; i < m_.fileActions.size(); ++i)
            if (actionOn_[i]) acts.push_back(m_.fileActions[i].id);
        on.setFileActions(m_.id, std::move(acts));
        if (!on.save()) {
            state_ = State::Failed;
            error_ = "installed, but couldn't turn it on (" + plugins::enabledPath() + ")";
            return;
        }
        // Its storage now, while the person watches (the first image takes a moment to make).
        if (!m_.appPart.empty() && sto::state() == sto::State::Unlocked) {
            std::string why;
            sto::setPublisher(publisher_);
            if (const int fd = sto::openApp(m_.id, why); fd >= 0) ::close(fd);
            else storageNote_ = "Its storage isn't ready: " + why;
        }
        state_ = State::Done;
    }

    void removeKeepStorage() {
        std::error_code ec;
        for (const auto &p : plugins::discover()) {
            if (p.manifest.id != m_.id || p.system || p.preinstalled) continue;
            if (!p.image.empty()) {
                std::filesystem::remove(p.image, ec);
                if (!ec && !p.dir.empty()) std::filesystem::remove_all(p.dir, ec);
            } else if (!p.dir.empty()) {
                std::filesystem::remove_all(p.dir, ec);
            }
        }
        plugins::EnabledList on;
        on.load();
        on.disable(m_.id);  // keeps publisher and class pins while preserved storage remains
        on.save();
        if (ec) {
            state_ = State::Failed;
            error_ = "Couldn't remove the installed package: " + ec.message();
        } else {
            state_ = State::Removed;
        }
    }

    void act(const kit::Event &e) {
        if (e.kind != kit::Event::Click) return;
        if (e.is("inst/cancel") || e.is("inst/close")) done_ = true;
        else if (e.is("inst/ok") && state_ == State::Review && error_.empty()) install();
        else if (e.is("inst/remove-keep") && state_ == State::Review && classTransition_) removeKeepStorage();
        else if (std::string rest; e.under("inst/action/", &rest) && state_ == State::Review) {
            const size_t i = size_t(std::atoi(rest.c_str()));
            if (i < actionOn_.size()) actionOn_[i] = !actionOn_[i];
        }
        else if (e.is("inst/usebar") && !m_.barStyles.empty()) {
            sendWm("SET_BAR_STYLE " + barStyleId(m_.id, m_.barStyles.front().id));
            done_ = true;
        }
        else if (e.is("inst/usestyle") && !m_.styles.empty()) {
            sendWm("STYLE_ASK " + stillwater::ui::style::packageId(m_.id, m_.styles.front().id));  // the system asks: its card, not ours
            done_ = true;
        }
        else if (e.is("inst/open")) {
            if (!m_.apps.empty()) spawn({"stillwater-app", m_.id, m_.apps.front().id});
            else spawn({"stillwater-settings", "--page", "plugins/" + m_.id});
            done_ = true;
        }
    }

    void paint() {
        dirty_ = false;
        SkCanvas *c = wl_->record();
        const float W = float(wl_->width), H = float(wl_->height);
        ui_.begin(c, d_.gpu(), theme_, monoMs(), 12, W, H);
        const kit::Palette &P = ui_.pal();
        kit::fill(ui_, {0, 0, W, H}, 0, P.windowBody);
        const std::string name = m_.name.empty() ? m_.id : m_.name;
        const float tw = W - 2 * kPad;

        // Who it is.
        const std::string icon = !m_.icon.empty() && m_.icon.rfind("assets/", 0) != 0 ? m_.icon
                                 : !m_.apps.empty() && !m_.apps.front().icon.empty() ? m_.apps.front().icon
                                 : !m_.languages.empty() ? "translate"
                                 : "deployed_code";
        if (error_.empty() && !m_.preview.empty()) {
            plugins::preview::tile(ui_, {kPad, 20, 64, 64}, m_, "");  // docs/plugins.md "Icon and preview"
        } else {
            kit::fill(ui_, {kPad, 24, 56, 56}, 56 * plugins::preview::roundness(), P.primaryContainer);
            kit::glyph(ui_, error_.empty() ? icon : "error", kPad + 28, 52, 30, P.colorOnPrimaryContainer);
        }
        std::string heading;
        switch (state_) {
        case State::Review:
            heading = !error_.empty()                                 ? stillwater::i18n::tr("installer.cantInstall", "Can't install this")
                      : installedVersion_.empty()                     ? stillwater::i18n::tr("installer.installTitle", "Install") + " " + name + "?"
                      : installedVersion_ == m_.version               ? stillwater::i18n::tr("installer.reinstallTitle", "Reinstall") + " " + name + "?"
                      : stillwater::appimage::compareVersions(m_.version, installedVersion_) > 0 ? "Update " + name + "?"
                                                                                                  : "Replace " + name + "?";
            break;
        case State::Installing: heading = stillwater::i18n::tr("installer.installing", "Installing") + " " + name + "…"; break;
        case State::Done: heading = name + " " + stillwater::i18n::tr("installer.installed", "is installed"); break;
        case State::Removed: heading = name + " removed"; break;
        case State::Failed: heading = stillwater::i18n::tr("installer.failed", "Couldn't install") + " " + name; break;
        }
        kit::label(ui_, heading, {kPad + 72, 26, tw - 72, 30}, kit::type::titleLarge, P.colorOnSurface);
        std::string sub = m_.version.empty() ? "" : "Version " + m_.version;
        if (!installedVersion_.empty() && installedVersion_ != m_.version && state_ == State::Review) sub += " (you have " + installedVersion_ + ")";
        if (!m_.author.empty()) sub += (sub.empty() ? "" : " · ") + m_.author;
        if (sub.empty()) sub = std::filesystem::path(image_).filename().string();
        kit::label(ui_, sub, {kPad + 72, 56, tw - 72, 20}, kit::type::bodyMedium, P.colorOnSurfaceVariant);

        float y = 100;
        const float listTop = y, listH = std::max(60.f, H - kFooterH - listTop);
        ui_.hit("inst/list", {0, listTop, W, listH}, 0, kit::kWheel);
        {
            kit::Ui::Scope scope(ui_, {0, listTop, W, listH}, 0, -kit::pixelOffset(ui_, scroll_));
            float cy = listTop;
            auto para = [&](const std::string &s, kit::Font f, stillwater::ui::Rgba col, int maxLines) {
                const auto ls = kit::wrap(ui_, s, f, tw, maxLines);
                cy = kit::lines(ui_, ls, kPad, cy + f.size, f.size * 1.4f, f, col) + 6;
            };
            if (!error_.empty()) {
                para(error_, kit::type::bodyMedium, P.errorColor, 6);
            } else if (state_ == State::Done) {
                if (!m_.barStyles.empty() && m_.apps.empty())
                    para("It is on. Use its bar now, or later from Settings > Desktop > Bar.", kit::type::bodyMedium, P.colorOnSurface, 3);
                else para(m_.apps.empty() ? "It is on: Settings > Plugins shows it and what it may do."
                                     : "It is on, with what it asked for. Open it now, or later from your apps.",
                     kit::type::bodyMedium, P.colorOnSurface, 3);
                if (!storageNote_.empty()) para(storageNote_, kit::type::bodySmall, P.colorOnSurfaceVariant, 3);
                para("Settings > Plugins changes what it may do, or turns it off.", kit::type::bodySmall, P.colorOnSurfaceVariant, 2);
            } else if (state_ == State::Removed) {
                para("The installed package was removed. Its existing storage was preserved untouched, and its class and publisher pins were kept.",
                     kit::type::bodyMedium, P.colorOnSurface, 4);
            } else {
                if (classTransition_) {
                    para("Warning: plugin class changed (" + oldClass_ + " → " + newClass_ +
                             "). Continuing will wipe this app's existing storage and allow the new version access. "
                             "Removing it will keep the existing storage untouched.",
                         kit::type::bodyMedium, P.errorColor, 6);
                    if (!m_.appPart.empty())
                        para("If encrypted app storage is active, finish wiping its image with: sudo stillwater-storage reset-class " + m_.id,
                             kit::type::bodySmall, P.colorOnSurfaceVariant, 3);
                    cy += 4;
                }
                if (!unconfirmed_.empty()) para(unconfirmed_, kit::type::bodyMedium, P.errorColor, 6);
                if (!m_.description.empty()) para(m_.description, kit::type::bodyMedium, P.colorOnSurface, 4);
                para(publisherLine_, kit::type::bodySmall, P.colorOnSurfaceVariant, 2);
                cy += 6;
                kit::label(ui_, asks_.empty() ? stillwater::i18n::tr("installer.asksNothing", "It asks for nothing")
                                              : stillwater::i18n::tr("installer.asksHeading", "It will be able to"),
                           {kPad, cy, tw, 22}, kit::type::titleSmall, P.colorOnSurface);
                cy += 30;
                const float cardTop = cy;
                const float cardH = float(asks_.size()) * kRow + 8;
                if (!asks_.empty()) kit::fill(ui_, {kPad - 8, cardTop, tw + 16, cardH}, ui_.shapeRadius(cardH), P.surfaceContainer);
                cy += 4;
                for (const auto &a : asks_) {
                    kit::glyph(ui_, a.icon, kPad + 16, cy + kRow / 2, 22, P.primary);
                    kit::label(ui_, a.title, {kPad + 44, cy + 6, tw - 52, 20}, kit::type::bodyLarge, P.colorOnSurface);
                    kit::label(ui_, a.detail, {kPad + 44, cy + 26, tw - 52, 18}, kit::type::bodySmall, P.colorOnSurfaceVariant);
                    cy += kRow;
                }
                // Its helpers, each with its switch: an entry in Files' menu that opens the app with the files.
                if (!m_.fileActions.empty()) {
                    cy += 16;
                    kit::label(ui_, "It adds", {kPad, cy, tw, 22}, kit::type::titleSmall, P.colorOnSurface);
                    cy += 30;
                    const float hH = float(m_.fileActions.size()) * kRow + 8;
                    kit::fill(ui_, {kPad - 8, cy, tw + 16, hH}, ui_.shapeRadius(hH), P.surfaceContainer);
                    cy += 4;
                    for (size_t i = 0; i < m_.fileActions.size(); ++i) {
                        const auto &a = m_.fileActions[i];
                        const std::string id = "inst/action/" + std::to_string(i);
                        ui_.hit(id, {kPad - 8, cy, tw + 16, kRow}, 0, kit::kClick);
                        kit::glyph(ui_, a.icon, kPad + 16, cy + kRow / 2, 22, P.primary);
                        kit::label(ui_, "“" + a.title + "” in Files' menu", {kPad + 44, cy + 6, tw - 52 - kit::kSwitchW - 8, 20},
                                   kit::type::bodyLarge, P.colorOnSurface);
                        kit::label(ui_, "For " + typesInWords(a.types) + (a.multiple ? ", one or several at once" : ", one at a time"),
                                   {kPad + 44, cy + 26, tw - 52 - kit::kSwitchW - 8, 18}, kit::type::bodySmall, P.colorOnSurfaceVariant);
                        kit::toggleSwitch(ui_, id, kPad + tw - kit::kSwitchW - 4, cy + (kRow - kit::kSwitchH) / 2, actionOn_[i], true, false);
                        cy += kRow;
                    }
                    cy += 4;
                    para("Files it opens this way it can read, and save new files beside them; it can't change them or see the rest of the folder.",
                         kit::type::bodySmall, P.colorOnSurfaceVariant, 3);
                }
                // Language contributions (UI packs, keyboard layouts, IME, autocorrect).
                if (!m_.languages.empty()) {
                    cy += 16;
                    kit::label(ui_, stillwater::i18n::tr("installer.languagesSection", "Languages it adds"), {kPad, cy, tw, 22}, kit::type::titleSmall, P.colorOnSurface);
                    cy += 30;
                    const float lH = float(m_.languages.size()) * kRow + 8;
                    kit::fill(ui_, {kPad - 8, cy, tw + 16, lH}, ui_.shapeRadius(lH), P.surfaceContainer);
                    cy += 4;
                    for (const auto &ld : m_.languages) {
                        std::string caps;
                        if (ld.ui && ld.ui->any()) caps += stillwater::i18n::tr("installer.uiTranslations", "UI translations");
                        if (!ld.inputs.empty()) {
                            caps += (caps.empty() ? "" : " · ") +
                                    stillwater::i18n::trn("installer.inputCount", "{n} input source", "{n} input sources", int64_t(ld.inputs.size()));
                        }
                        if (caps.empty()) caps = ld.locale;
                        kit::glyph(ui_, "translate", kPad + 16, cy + kRow / 2, 22, P.primary);
                        kit::label(ui_, ld.nativeName + " (" + ld.locale + ")", {kPad + 44, cy + 6, tw - 52, 20},
                                   kit::type::bodyLarge, P.colorOnSurface);
                        kit::label(ui_, caps, {kPad + 44, cy + 26, tw - 52, 18}, kit::type::bodySmall, P.colorOnSurfaceVariant);
                        cy += kRow;
                    }
                }
                cy += 16;
                const auto kind = img::kindOf(image_);
                const std::string where = kind == img::Kind::App ? "Applications" : kind == img::Kind::Lang ? "Languages" : "Plugins";
                para("It is kept in your " + where + " folder, for you only. You can change what it may do in Settings > Plugins.",
                     kit::type::bodySmall, P.colorOnSurfaceVariant, 3);
            }
            maxScroll_ = std::max(0.f, cy + scroll_ - listTop - listH + 8);
        }
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);

        // The buttons.
        kit::fill(ui_, {0, H - kFooterH, W, 1}, 0, kit::fade(P.outlineVariant, 0.5f));
        const float by = H - kFooterH + (kFooterH - 40) / 2;
        auto pills = [&](const kit::PillSpec &main, const std::string &mainId, const kit::PillSpec *second, const std::string &secondId) {
            const float mw = kit::pillWidth(ui_, main);
            kit::pillButton(ui_, mainId, W - kPad - mw, by, main);
            if (second) kit::pillButton(ui_, secondId, W - kPad - mw - 8 - kit::pillWidth(ui_, *second), by, *second);
        };
        if (state_ == State::Review && error_.empty()) {
            if (classTransition_) {
                const kit::PillSpec wipe{.text = "Wipe storage & continue", .variant = kit::PillVariant::Filled, .destructive = true, .compact = false};
                const kit::PillSpec rem{.text = "Remove & keep storage", .variant = kit::PillVariant::Outlined, .compact = false};
                const kit::PillSpec cancel{.text = stillwater::i18n::tr("common.cancel", "Cancel"), .variant = kit::PillVariant::Text, .compact = false};
                const float ww = kit::pillWidth(ui_, wipe), rw = kit::pillWidth(ui_, rem), cw = kit::pillWidth(ui_, cancel);
                kit::pillButton(ui_, "inst/ok", W - kPad - ww, by, wipe);
                kit::pillButton(ui_, "inst/remove-keep", W - kPad - ww - 8 - rw, by, rem);
                kit::pillButton(ui_, "inst/cancel", W - kPad - ww - 8 - rw - 8 - cw, by, cancel);
            } else {
                const std::string verb = heading.substr(0, heading.find(' '));
                const kit::PillSpec ok{.text = verb, .variant = kit::PillVariant::Filled, .compact = false};
                const kit::PillSpec cancel{.text = stillwater::i18n::tr("common.cancel", "Cancel"), .variant = kit::PillVariant::Text, .compact = false};
                pills(ok, "inst/ok", &cancel, "inst/cancel");
            }
        } else if (state_ == State::Installing) {
            const kit::PillSpec wait{.text = stillwater::i18n::tr("installer.installing", "Installing") + "…", .variant = kit::PillVariant::Tonal, .compact = false, .enabled = false};
            pills(wait, "inst/wait", nullptr, {});
        } else if (state_ == State::Done) {
            const kit::PillSpec close{.text = stillwater::i18n::tr("common.close", "Close"), .variant = kit::PillVariant::Text, .compact = false};
            if (!m_.barStyles.empty() && m_.apps.empty()) {
                const kit::PillSpec use{.text = stillwater::i18n::tr("installer.useBar", "Use this bar"), .variant = kit::PillVariant::Filled, .compact = false};
                pills(use, "inst/usebar", &close, "inst/close");
            } else if (!m_.styles.empty() && m_.apps.empty()) {
                const kit::PillSpec use{.text = stillwater::i18n::tr("installer.useStyle", "Use this style") + "\u2026", .variant = kit::PillVariant::Filled, .compact = false};
                pills(use, "inst/usestyle", &close, "inst/close");
            } else {
                const kit::PillSpec open{.text = stillwater::i18n::tr("common.open", "Open"), .variant = kit::PillVariant::Filled, .compact = false};
                pills(open, "inst/open", &close, "inst/close");
            }
        } else {
            const kit::PillSpec close{.text = stillwater::i18n::tr("common.close", "Close"), .variant = kit::PillVariant::Filled, .compact = false};
            pills(close, "inst/close", nullptr, {});
        }
        ui_.end();
        wl_->touch(ui_.touchAreas());
        wl_->present();
        if (ui_.moving()) dirty_ = true;
    }

    Display &d_;
    std::string image_;
    bool move_ = false;
    stillwater::ui::Theme theme_;
    kit::Ui ui_;
    std::string title_;
    std::unique_ptr<Reach> reach_;
    std::unique_ptr<Window> wl_;
    plugins::Manifest m_;
    std::string error_, installedVersion_, storageNote_, publisher_, publisherLine_, unconfirmed_;
    std::string oldClass_, newClass_;
    bool classTransition_ = false;
    std::vector<Ask> asks_;
    std::vector<bool> actionOn_;  // each of m_.fileActions: the switch
    State state_ = State::Review;
    bool dirty_ = true, done_ = false, pressed_ = false, pendingInstall_ = false;
    float scroll_ = 0, maxScroll_ = 0;
};

}  // namespace

int runInstaller(Display &d, const std::string &image, bool move) {
    Installer inst(d, image, move);
    return inst.run();
}

}  // namespace swapp
