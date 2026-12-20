#include "dnd.hpp"

#include "wl.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

namespace swapp {

namespace {

constexpr uint32_t kCopy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
constexpr size_t kMaxDrop = 4u << 20;
constexpr int kReadMs = 1500;  // the whole read: a source that stalls holds the app no longer

// Best first; files come as their paths.
const char *const kTypes[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", "text/uri-list"};

int hexOf(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// A text/uri-list as text: the files' paths (other addresses as they are), one a line.
std::string pathsOf(const std::string &data) {
    std::string out;
    for (size_t at = 0; at < data.size();) {
        const size_t nl = std::min(data.find('\n', at), data.size());
        std::string line = data.substr(at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file://", 0) == 0) {
            const size_t slash = line.find('/', 7);
            line = slash == std::string::npos ? std::string() : line.substr(slash);
            std::string dec;
            for (size_t i = 0; i < line.size(); ++i) {
                if (line[i] == '%' && i + 2 < line.size() && hexOf(line[i + 1]) >= 0 && hexOf(line[i + 2]) >= 0) {
                    dec += char(hexOf(line[i + 1]) * 16 + hexOf(line[i + 2]));
                    i += 2;
                } else dec += line[i];
            }
            line = std::move(dec);
        }
        if (line.empty()) continue;
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

}  // namespace

std::string TextDnd::Offer::text() const {
    for (const char *t : kTypes)
        for (const std::string &m : mimes)
            if (m == t) return m;
    return {};
}

TextDnd::TextDnd(Display &d) : d_(d) {
    if (!d.data || !d.seat) return;
    device_ = wl_data_device_manager_get_data_device(d.data, d.seat);
    static const wl_data_offer_listener offerListener = {
        [](void *p, wl_data_offer *o, const char *mime) {
            auto &offers = static_cast<TextDnd *>(p)->offers_;
            if (auto it = offers.find(o); it != offers.end()) it->second.mimes.emplace_back(mime);
        },
        [](void *, wl_data_offer *, uint32_t) {},
        [](void *p, wl_data_offer *o, uint32_t action) {
            auto &offers = static_cast<TextDnd *>(p)->offers_;
            if (auto it = offers.find(o); it != offers.end()) it->second.action = action;
        }};
    static const wl_data_device_listener listener = {
        [](void *p, wl_data_device *, wl_data_offer *o) {
            static_cast<TextDnd *>(p)->offers_[o];
            wl_data_offer_add_listener(o, &offerListener, p);
        },
        [](void *p, wl_data_device *, uint32_t serial, wl_surface *s, wl_fixed_t x, wl_fixed_t y, wl_data_offer *o) {
            auto &t = *static_cast<TextDnd *>(p);
            t.serial_ = serial;
            t.cur_ = o;
            t.win_ = t.d_.find(s);
            t.taken_ = -1;
            t.motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
        },
        [](void *p, wl_data_device *) {
            auto &t = *static_cast<TextDnd *>(p);
            if (t.win_ && t.leave) t.leave(t.win_);
            t.dropOffer();
        },
        [](void *p, wl_data_device *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
            static_cast<TextDnd *>(p)->motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
        },
        [](void *p, wl_data_device *) {
            auto &t = *static_cast<TextDnd *>(p);
            auto it = t.cur_ ? t.offers_.find(t.cur_) : t.offers_.end();
            if (t.taken_ == 1 && t.win_ && it != t.offers_.end()) {
                // Our own drag: never read back through the compositor (we would wait on ourselves).
                const std::string mime = it->second.text();
                std::string text = t.source_ ? t.text_ : t.read(t.cur_, mime);
                if (!t.source_ && mime == "text/uri-list") text = pathsOf(text);
                if (wl_data_offer_get_version(t.cur_) >= 3 && it->second.action) wl_data_offer_finish(t.cur_);
                Window *w = t.win_;
                t.dropOffer();
                if (t.drop) t.drop(w, t.x_, t.y_, text);
                return;
            }
            if (t.win_ && t.leave) t.leave(t.win_);
            t.dropOffer();
        },
        // The clipboard's offer: not ours to read (wl-paste does). The one before it goes.
        [](void *p, wl_data_device *, wl_data_offer *o) {
            auto &t = *static_cast<TextDnd *>(p);
            for (auto it = t.offers_.begin(); it != t.offers_.end();) {
                if (it->first == o || it->first == t.cur_) {
                    ++it;
                    continue;
                }
                wl_data_offer_destroy(it->first);
                it = t.offers_.erase(it);
            }
        }};
    wl_data_device_add_listener(device_, &listener, this);
}

TextDnd::~TextDnd() {
    endSource();
    for (auto &[o, info] : offers_) wl_data_offer_destroy(o);
    if (!device_) return;
    if (wl_data_device_get_version(device_) >= 2) wl_data_device_release(device_);
    else wl_data_device_destroy(device_);
}

void TextDnd::motion(double x, double y) {
    x_ = x, y_ = y;
    auto it = cur_ ? offers_.find(cur_) : offers_.end();
    if (it == offers_.end()) return;
    const std::string mime = it->second.text();
    const int take = win_ && !mime.empty() && over && over(win_, x, y) ? 1 : 0;
    if (take == taken_) return;
    taken_ = take;
    wl_data_offer_accept(cur_, serial_, take ? mime.c_str() : nullptr);
    if (wl_data_offer_get_version(cur_) >= 3) wl_data_offer_set_actions(cur_, take ? kCopy : 0, take ? kCopy : 0);
}

void TextDnd::dropOffer() {
    if (cur_ && offers_.erase(cur_)) wl_data_offer_destroy(cur_);
    cur_ = nullptr;
    win_ = nullptr;
    taken_ = -1;
}

void TextDnd::forget(Window *w) {
    if (win_ == w) win_ = nullptr;
}

std::string TextDnd::read(wl_data_offer *o, const std::string &mime) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return {};
    wl_data_offer_receive(o, mime.c_str(), fds[1]);
    close(fds[1]);
    wl_display_flush(d_.display);
    using clock = std::chrono::steady_clock;
    const auto until = clock::now() + std::chrono::milliseconds(kReadMs);
    std::string out;
    char buf[16384];
    while (out.size() < kMaxDrop) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - clock::now()).count();
        pollfd pf{fds[0], POLLIN, 0};
        if (left <= 0 || poll(&pf, 1, int(left)) <= 0) break;
        const ssize_t n = ::read(fds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out.append(buf, size_t(n));
    }
    close(fds[0]);
    return out;
}

void TextDnd::endSource() {
    if (source_) wl_data_source_destroy(source_);
    if (icon_) wl_surface_destroy(icon_);
    if (iconBuffer_) wl_buffer_destroy(iconBuffer_);
    source_ = nullptr;
    icon_ = nullptr;
    iconBuffer_ = nullptr;
    text_.clear();
}

bool TextDnd::start(Window *w, uint32_t serial, const std::string &text, const Icon &icon) {
    if (!device_ || source_ || !w || !serial || text.empty()) return false;
    text_ = text;
    source_ = wl_data_device_manager_create_data_source(d_.data);
    static const wl_data_source_listener listener = {
        [](void *, wl_data_source *, const char *) {},
        // Written on a thread of its own: a reader that takes its time doesn't hold the app.
        [](void *p, wl_data_source *, const char *, int32_t fd) {
            std::thread([fd, text = static_cast<TextDnd *>(p)->text_] {
                for (size_t at = 0; at < text.size();) {
                    const ssize_t n = write(fd, text.data() + at, text.size() - at);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    at += size_t(n);
                }
                close(fd);
            }).detach();
        },
        [](void *p, wl_data_source *) {
            auto &t = *static_cast<TextDnd *>(p);
            t.endSource();
            if (t.ended) t.ended();
        },
        [](void *, wl_data_source *) {},
        [](void *p, wl_data_source *) {
            auto &t = *static_cast<TextDnd *>(p);
            t.endSource();
            if (t.ended) t.ended();
        },
        [](void *, wl_data_source *, uint32_t) {}};
    wl_data_source_add_listener(source_, &listener, this);
    for (const char *t : kTypes)
        if (std::strcmp(t, "text/uri-list") != 0) wl_data_source_offer(source_, t);
    if (wl_data_source_get_version(source_) >= 3) wl_data_source_set_actions(source_, kCopy);

    const size_t bytes = icon.px.size() * 4;
    if (d_.shm && bytes && icon.px.size() == size_t(icon.w) * size_t(icon.h)) {
        const int fd = memfd_create("stillwater-app-drag", MFD_CLOEXEC);
        if (fd >= 0 && ftruncate(fd, off_t(bytes)) == 0 && pwrite(fd, icon.px.data(), bytes, 0) == ssize_t(bytes)) {
            wl_shm_pool *pool = wl_shm_create_pool(d_.shm, fd, int32_t(bytes));
            iconBuffer_ = wl_shm_pool_create_buffer(pool, 0, icon.w, icon.h, icon.w * 4, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            icon_ = wl_compositor_create_surface(d_.compositor);
        }
        if (fd >= 0) close(fd);
    }
    wl_data_device_start_drag(device_, source_, w->surface, icon_, serial);
    if (icon_) {
        wl_surface_set_buffer_scale(icon_, icon.scale);
        const bool offset = wl_surface_get_version(icon_) >= 5;
        wl_surface_attach(icon_, iconBuffer_, offset ? 0 : icon.dx, offset ? 0 : icon.dy);
        if (offset) wl_surface_offset(icon_, icon.dx, icon.dy);
        wl_surface_damage_buffer(icon_, 0, 0, icon.w, icon.h);
        wl_surface_commit(icon_);
    }
    wl_display_flush(d_.display);
    return true;
}

}  // namespace swapp
