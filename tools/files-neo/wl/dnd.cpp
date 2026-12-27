#include "wl/dnd.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

namespace files::wl {
namespace {
std::string pctEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out.push_back(char(c));
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}
std::string pctDecode(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            out.push_back(char(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else out.push_back(s[i]);
    }
    return out;
}
}  // namespace

void writeAll(int fd, const std::string &payload) {
    size_t off = 0;
    while (off < payload.size()) {
        const ssize_t n = write(fd, payload.data() + off, payload.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += size_t(n);
    }
}

// file:///a%20b -> /a b; "" for anything not a local file
std::string uriToPath(std::string line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    if (line.rfind("file://", 0) != 0) return {};
    line = line.substr(7);
    if (!line.empty() && line[0] != '/') {  // file://host/path
        const size_t sl = line.find('/');
        line = sl == std::string::npos ? "" : line.substr(sl);
    }
    return pctDecode(line);
}

bool Dnd::Offer::uris() const {
    for (const auto &m : mimes) if (m == "text/uri-list") return true;
    return false;
}

Dnd::Dnd(Display &wl) : wl_(wl) {
    if (!wl.dataManager || !wl.seat) return;
    device_ = wl_data_device_manager_get_data_device(wl.dataManager, wl.seat);
    static const wl_data_offer_listener offerListener = {
        [](void *p, wl_data_offer *, const char *mime) { static_cast<Offer *>(p)->mimes.emplace_back(mime); },
        [](void *, wl_data_offer *, uint32_t) {},
        [](void *p, wl_data_offer *, uint32_t a) { static_cast<Offer *>(p)->action = a; },
    };
    static const wl_data_device_listener listener = {
        // data_offer
        [](void *p, wl_data_device *, wl_data_offer *id) {
            auto &d = *static_cast<Dnd *>(p);
            auto o = std::make_unique<Offer>();
            o->self = &d;
            o->offer = id;
            wl_data_offer_add_listener(id, &offerListener, o.get());
            d.offers_[id] = std::move(o);
        },
        // enter
        [](void *p, wl_data_device *, uint32_t serial, wl_surface *, wl_fixed_t x, wl_fixed_t y, wl_data_offer *id) {
            auto &d = *static_cast<Dnd *>(p);
            d.serial_ = serial;
            d.lastAction_ = 0xffffffffu;
            auto it = d.offers_.find(id);
            d.cur_ = it != d.offers_.end() ? it->second.get() : nullptr;
            if (!d.cur_ || !d.cur_->uris()) return;
            if (d.enter) d.enter(wl_fixed_to_double(x), wl_fixed_to_double(y));
            if (d.cur_) {
                const uint32_t act = d.motion ? d.motion(wl_fixed_to_double(x), wl_fixed_to_double(y)) : 0;
                d.lastAction_ = act;
                wl_data_offer_accept(d.cur_->offer, d.serial_, act ? "text/uri-list" : nullptr);
                wl_data_offer_set_actions(d.cur_->offer, act ? (kCopy | kMove) : 0, act);
            }
        },
        // leave
        [](void *p, wl_data_device *) {
            auto &d = *static_cast<Dnd *>(p);
            if (d.cur_) {
                if (d.leave) d.leave();
                d.destroyOffer(d.cur_);
                d.cur_ = nullptr;
            }
        },
        // motion
        [](void *p, wl_data_device *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
            auto &d = *static_cast<Dnd *>(p);
            if (!d.cur_ || !d.cur_->uris()) return;
            const uint32_t act = d.motion ? d.motion(wl_fixed_to_double(x), wl_fixed_to_double(y)) : 0;
            if (act != d.lastAction_) {
                d.lastAction_ = act;
                wl_data_offer_accept(d.cur_->offer, d.serial_, act ? "text/uri-list" : nullptr);
                wl_data_offer_set_actions(d.cur_->offer, act ? (kCopy | kMove) : 0, act);
            }
        },
        // drop
        [](void *p, wl_data_device *) {
            auto &d = *static_cast<Dnd *>(p);
            Offer *o = d.cur_;
            if (!o) return;
            d.cur_ = nullptr;
            if (o->uris() && d.lastAction_ != 0 && d.lastAction_ != 0xffffffffu) {
                std::vector<std::string> paths = d.source_ ? d.sourcePaths_ : d.readUris(*o);
                const uint32_t act = o->action ? o->action : d.lastAction_;
                // Fixed positions arrive with motion; the app keeps the last one
                const bool taken = d.drop && d.drop(-1, -1, std::move(paths), act);
                // Destroyed unfinished, the offer cancels the source
                if (taken && o->action) wl_data_offer_finish(o->offer);
            }
            d.destroyOffer(o);
        },
        // selection: the clipboard's new offer (null: empty); the last one is dropped
        [](void *p, wl_data_device *, wl_data_offer *id) {
            auto &d = *static_cast<Dnd *>(p);
            for (auto it = d.offers_.begin(); it != d.offers_.end();) {
                if (it->second.get() != d.cur_ && it->first != id) { wl_data_offer_destroy(it->first); it = d.offers_.erase(it); }
                else ++it;
            }
            auto it = id ? d.offers_.find(id) : d.offers_.end();
            d.selection_ = it != d.offers_.end() ? it->second.get() : nullptr;
        },
    };
    wl_data_device_add_listener(device_, &listener, this);
}

Dnd::~Dnd() {
    endSource();
    if (selSource_) wl_data_source_destroy(selSource_);
    for (auto &kv : offers_) wl_data_offer_destroy(kv.first);
    offers_.clear();
    if (device_) wl_data_device_release(device_);
}

void Dnd::destroyOffer(Offer *o) {
    if (!o) return;
    if (o == selection_) selection_ = nullptr;
    wl_data_offer *w = o->offer;
    wl_data_offer_destroy(w);
    offers_.erase(w);
}

std::string Dnd::readOffer(Offer &o, const char *mime) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return {};
    wl_data_offer_receive(o.offer, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(wl_.display);
    std::string data;
    char buf[4096];
    for (;;) {
        pollfd pf{fds[0], POLLIN, 0};
        if (poll(&pf, 1, 1500) <= 0) break;
        const ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        data.append(buf, size_t(n));
        if (data.size() > (1u << 22)) break;
    }
    close(fds[0]);
    return data;
}

std::vector<std::string> Dnd::readUris(Offer &o) {
    std::vector<std::string> out;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return out;
    wl_data_offer_receive(o.offer, "text/uri-list", fds[1]);
    close(fds[1]);
    wl_display_flush(wl_.display);
    std::string data;
    char buf[4096];
    for (;;) {
        pollfd pf{fds[0], POLLIN, 0};
        const int r = poll(&pf, 1, 1500);
        if (r <= 0) break;
        const ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n <= 0) break;
        data.append(buf, size_t(n));
        if (data.size() > (1u << 22)) break;
    }
    close(fds[0]);
    size_t pos = 0;
    while (pos < data.size()) {
        size_t e = data.find_first_of("\r\n", pos);
        if (e == std::string::npos) e = data.size();
        std::string line = data.substr(pos, e - pos);
        pos = e + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file://", 0) == 0) {
            line = line.substr(7);
            if (!line.empty() && line[0] != '/') {  // file://host/path
                const size_t sl = line.find('/');
                line = sl == std::string::npos ? "" : line.substr(sl);
            }
            line = pctDecode(line);
            if (!line.empty()) out.push_back(line);
        }
    }
    return out;
}

void Dnd::setClipboard(const std::vector<std::string> &paths, bool cut, uint32_t serial) {
    if (!device_ || paths.empty()) return;
    if (selSource_) { wl_data_source_destroy(selSource_); selSource_ = nullptr; }
    selPaths_ = paths;
    selCut_ = cut;
    selSource_ = wl_data_device_manager_create_data_source(wl_.dataManager);
    static const wl_data_source_listener listener = {
        [](void *, wl_data_source *, const char *) {},
        // send: what a paste in another app (or ours) asks for
        [](void *p, wl_data_source *, const char *mime, int32_t fd) {
            auto &d = *static_cast<Dnd *>(p);
            std::string payload;
            if (!std::strcmp(mime, "x-special/gnome-copied-files")) {
                payload = d.selCut_ ? "cut" : "copy";
                for (const auto &path : d.selPaths_) payload += "\nfile://" + pctEncode(path);
            } else if (!std::strcmp(mime, "application/x-kde-cutselection")) {
                payload = d.selCut_ ? "1" : "0";
            } else if (!std::strcmp(mime, "text/uri-list")) {
                for (const auto &path : d.selPaths_) payload += "file://" + pctEncode(path) + "\r\n";
            } else {
                for (size_t i = 0; i < d.selPaths_.size(); ++i) payload += (i ? "\n" : "") + d.selPaths_[i];
            }
            writeAll(fd, payload);
            close(fd);
        },
        // cancelled: another client took the clipboard
        [](void *p, wl_data_source *s) {
            auto &d = *static_cast<Dnd *>(p);
            if (d.selSource_ == s) { d.selSource_ = nullptr; d.selPaths_.clear(); }
            wl_data_source_destroy(s);
        },
        [](void *, wl_data_source *) {},
        [](void *, wl_data_source *) {},
        [](void *, wl_data_source *, uint32_t) {},
    };
    wl_data_source_add_listener(selSource_, &listener, this);
    for (const char *m : {"x-special/gnome-copied-files", "application/x-kde-cutselection", "text/uri-list",
                          "text/plain;charset=utf-8", "text/plain", "UTF8_STRING"})
        wl_data_source_offer(selSource_, m);
    wl_data_device_set_selection(device_, selSource_, serial);
    wl_display_flush(wl_.display);
}

void Dnd::clearClipboard(uint32_t serial) {
    if (!device_ || !selSource_) return;
    wl_data_device_set_selection(device_, nullptr, serial);
    wl_data_source_destroy(selSource_);
    selSource_ = nullptr;
    selPaths_.clear();
    wl_display_flush(wl_.display);
}

bool Dnd::clipboardHasFiles() const {
    if (selSource_) return !selPaths_.empty();
    if (!selection_) return false;
    for (const auto &m : selection_->mimes)
        if (m == "x-special/gnome-copied-files" || m == "text/uri-list") return true;
    return false;
}

std::vector<std::string> Dnd::clipboardFiles(bool *cut) {
    *cut = false;
    // Ours: never read back through the compositor (we would wait on ourselves to answer)
    if (selSource_) { *cut = selCut_; return selPaths_; }
    if (!selection_) return {};
    auto has = [&](const char *m) {
        for (const auto &x : selection_->mimes) if (x == m) return true;
        return false;
    };
    std::vector<std::string> out;
    auto lines = [](const std::string &data) {
        std::vector<std::string> v;
        size_t pos = 0;
        while (pos < data.size()) {
            size_t e = data.find('\n', pos);
            if (e == std::string::npos) e = data.size();
            v.push_back(data.substr(pos, e - pos));
            pos = e + 1;
        }
        return v;
    };
    if (has("x-special/gnome-copied-files")) {
        const auto ls = lines(readOffer(*selection_, "x-special/gnome-copied-files"));
        if (!ls.empty()) {
            std::string first = ls[0];
            while (!first.empty() && (first.back() == '\r' || first.back() == ' ')) first.pop_back();
            *cut = first == "cut";
            for (size_t i = 1; i < ls.size(); ++i) if (auto p = uriToPath(ls[i]); !p.empty()) out.push_back(p);
            if (!out.empty()) return out;
        }
    }
    if (has("text/uri-list")) {
        for (const auto &l : lines(readOffer(*selection_, "text/uri-list")))
            if (!l.empty() && l[0] != '#') if (auto p = uriToPath(l); !p.empty()) out.push_back(p);
        if (has("application/x-kde-cutselection")) {
            std::string k = readOffer(*selection_, "application/x-kde-cutselection");
            *cut = !k.empty() && k[0] == '1';
        }
    }
    return out;
}

void Dnd::endSource() {
    if (source_) { wl_data_source_destroy(source_); source_ = nullptr; }
    if (iconBuffer_) { wl_buffer_destroy(iconBuffer_); iconBuffer_ = nullptr; }
    if (icon_) { wl_surface_destroy(icon_); icon_ = nullptr; }
}

bool Dnd::start(const std::vector<std::string> &paths, uint32_t serial, const std::vector<uint32_t> &argb,
                int w, int h, int bufScale, int hotX, int hotY) {
    if (!device_ || source_ || paths.empty()) return false;
    sourcePaths_ = paths;
    source_ = wl_data_device_manager_create_data_source(wl_.dataManager);
    static const wl_data_source_listener listener = {
        [](void *, wl_data_source *, const char *) {},
        // send
        [](void *p, wl_data_source *, const char *mime, int32_t fd) {
            auto &d = *static_cast<Dnd *>(p);
            std::string payload;
            const bool uri = !std::strcmp(mime, "text/uri-list");
            for (const auto &path : d.sourcePaths_) {
                if (uri) payload += "file://" + pctEncode(path) + "\r\n";
                else payload += path + "\n";
            }
            size_t off = 0;
            while (off < payload.size()) {
                const ssize_t n = write(fd, payload.data() + off, payload.size() - off);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                off += size_t(n);
            }
            close(fd);
        },
        // cancelled
        [](void *p, wl_data_source *) {
            auto &d = *static_cast<Dnd *>(p);
            d.endSource();
            if (d.sourceEnded) d.sourceEnded();
        },
        [](void *, wl_data_source *) {},  // dnd_drop_performed
        // dnd_finished
        [](void *p, wl_data_source *) {
            auto &d = *static_cast<Dnd *>(p);
            d.endSource();
            if (d.sourceEnded) d.sourceEnded();
        },
        [](void *, wl_data_source *, uint32_t) {},  // action
    };
    wl_data_source_add_listener(source_, &listener, this);
    wl_data_source_offer(source_, "text/uri-list");
    wl_data_source_offer(source_, "text/plain;charset=utf-8");
    wl_data_source_set_actions(source_, kCopy | kMove);

    if (wl_.shm && !argb.empty() && w > 0 && h > 0 && argb.size() >= size_t(w) * size_t(h)) {
        const size_t bytes = size_t(w) * size_t(h) * 4;
        const int fd = memfd_create("files-dnd-icon", MFD_CLOEXEC);
        if (fd >= 0 && ftruncate(fd, off_t(bytes)) == 0) {
            if (void *map = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); map != MAP_FAILED) {
                std::memcpy(map, argb.data(), bytes);
                munmap(map, bytes);
                wl_shm_pool *pool = wl_shm_create_pool(wl_.shm, fd, int(bytes));
                iconBuffer_ = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
                wl_shm_pool_destroy(pool);
                icon_ = wl_compositor_create_surface(wl_.compositor);
                wl_surface_set_buffer_scale(icon_, std::max(1, bufScale));
                wl_surface_attach(icon_, iconBuffer_, 0, 0);
                if (wl_surface_get_version(icon_) >= 5) wl_surface_offset(icon_, -hotX, -hotY);
                wl_surface_commit(icon_);
            }
        }
        if (fd >= 0) close(fd);
    }
    wl_data_device_start_drag(device_, source_, wl_.surface, icon_, serial);
    wl_display_flush(wl_.display);
    return true;
}

}  // namespace files::wl
