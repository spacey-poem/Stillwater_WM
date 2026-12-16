#include "tray.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace vault {

namespace {

constexpr const char *kItemPath = "/StatusNotifierItem";
constexpr const char *kItemIface = "org.kde.StatusNotifierItem";
constexpr const char *kMenuPath = "/MenuBar";
constexpr const char *kMenuIface = "com.canonical.dbusmenu";
constexpr const char *kWatcher = "org.kde.StatusNotifierWatcher";

enum MenuId { kRoot = 0, kOpen = 1, kSep = 2, kStatus = 3, kLock = 4 };

std::string bytesText(int64_t b) {
    char buf[32];
    if (b < 1024 * 1024) std::snprintf(buf, sizeof buf, "%lld KB", (long long)((b + 1023) / 1024));
    else if (b < 1024LL * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f MB", double(b) / (1024.0 * 1024));
    else std::snprintf(buf, sizeof buf, "%.2f GB", double(b) / (1024.0 * 1024 * 1024));
    return buf;
}

double fraction(const TrayState &s) {
    if (s.total <= 0) return 0;
    return std::clamp(double(s.sent) / double(s.total), 0.0, 1.0);
}

bool busy(const TrayState &s) { return s.uploading > 0 || s.adding > 0 || s.indexPending; }

}  // namespace

std::string Tray::statusLine(const TrayState &s) {
    std::string line;
    if (s.uploading > 0) {
        const int pct = int(std::floor(fraction(s) * 100));
        line = "Uploading " + std::to_string(s.uploading) + (s.uploading == 1 ? " file" : " files");
        if (s.total > 0) line += " · " + std::to_string(pct) + "% · " + bytesText(std::max<int64_t>(0, s.total - s.sent)) + " left";
    } else if (s.adding > 0) {
        line = "Adding " + std::to_string(s.adding) + (s.adding == 1 ? " file" : " files");
    } else if (s.indexPending) {
        line = "Saving the vault's list of files";
    } else {
        line = s.mounted ? "Everything is uploaded" : "Locked";
    }
    if (s.failing) line += " (the drive isn't taking it yet: trying again)";
    if (!s.mounted && busy(s)) line = "Locked · " + line;
    return line;
}

// A padlock in white on a round badge, a ring around it for the uploads. Drawn by coverage, 4x4
// samples a pixel.
std::string Tray::pixmap(int size, const TrayState &s) {
    std::string out(size_t(size) * size * 4, '\0');
    const bool ring = s.uploading > 0 || s.indexPending;
    const double frac = s.uploading > 0 ? std::max(0.04, fraction(s)) : 0.04;
    // The badge: the vault's blue while open, slate while locked.
    const double bgR = s.mounted ? 0.20 : 0.36, bgG = s.mounted ? 0.42 : 0.40, bgB = s.mounted ? 0.70 : 0.46;
    const double badge = ring ? 0.40 : 0.48;
    constexpr int kSub = 4;
    for (int py = 0; py < size; ++py) {
        for (int px = 0; px < size; ++px) {
            double a = 0, r = 0, g = 0, b = 0;  // premultiplied, summed over samples
            for (int sy = 0; sy < kSub; ++sy)
                for (int sx = 0; sx < kSub; ++sx) {
                    const double x = (px + (sx + 0.5) / kSub) / size, y = (py + (sy + 0.5) / kSub) / size;
                    const double dx = x - 0.5, dy = y - 0.5, dist = std::sqrt(dx * dx + dy * dy);
                    double ca = 0, cr = 0, cg = 0, cb = 0;
                    auto over = [&](double cr2, double cg2, double cb2, double ca2) {
                        cr = cr2 * ca2 + cr * (1 - ca2);
                        cg = cg2 * ca2 + cg * (1 - ca2);
                        cb = cb2 * ca2 + cb * (1 - ca2);
                        ca = ca2 + ca * (1 - ca2);
                    };
                    if (dist <= badge) over(bgR, bgG, bgB, 1);
                    // The lock, scaled into the badge.
                    const double k = badge / 0.48;
                    const double lx = 0.5 + dx / k, ly = 0.5 + dy / k;
                    const bool body = lx >= 0.30 && lx <= 0.70 && ly >= 0.47 && ly <= 0.76;
                    // Shackle: a half ring over the body, its legs down to it; open: lifted, one leg.
                    const double lift = s.mounted ? 0.07 : 0.0;
                    const double cx = 0.5, cy = 0.44 - lift;
                    const double sdx = lx - cx, sdy = ly - cy, sd = std::sqrt(sdx * sdx + sdy * sdy);
                    const bool arc = ly <= cy && sd <= 0.145 && sd >= 0.085;
                    const bool legL = ly > cy && ly < 0.47 && lx >= cx - 0.145 && lx <= cx - 0.085;
                    const bool legR = !s.mounted && ly > cy && ly < 0.47 && lx >= cx + 0.085 && lx <= cx + 0.145;
                    if (body || arc || legL || legR) over(1, 1, 1, 1);
                    // The keyhole
                    if (body && std::hypot(lx - 0.5, ly - 0.585) < 0.04) over(bgR, bgG, bgB, 1);
                    if (ring && dist >= 0.43 && dist <= 0.5) {
                        double ang = std::atan2(dx, -dy);  // 0 at the top, clockwise
                        if (ang < 0) ang += 2 * M_PI;
                        if (ang / (2 * M_PI) <= frac) over(0.36, 0.62, 0.95, 1);
                        else over(0.55, 0.60, 0.66, 0.55);
                    }
                    a += ca, r += cr, g += cg, b += cb;
                }
            const double n = kSub * kSub;
            a /= n, r /= n, g /= n, b /= n;
            // Stored straight (not premultiplied).
            const double ur = a > 0 ? r / a : 0, ug = a > 0 ? g / a : 0, ub = a > 0 ? b / a : 0;
            char *p = out.data() + (size_t(py) * size + px) * 4;
            p[0] = char(std::lround(a * 255));
            p[1] = char(std::lround(ur * 255));
            p[2] = char(std::lround(ug * 255));
            p[3] = char(std::lround(ub * 255));
        }
    }
    return out;
}

struct Tray::Impl {
    std::function<void()> onOpen, onLock;
    std::mutex m;
    TrayState state, pending;
    bool dirty = false;
    std::atomic<bool> quit{false};
    int wakeFd = -1;
    std::thread thread;
    sd_bus *bus = nullptr;
    sd_bus_slot *itemSlot = nullptr, *menuSlot = nullptr, *matchSlot = nullptr;
    std::string busName;
    uint32_t revision = 1;

    TrayState snapshot() {
        std::lock_guard l(m);
        return state;
    }

    void registerWithWatcher() {
        sd_bus_call_method_async(bus, nullptr, kWatcher, "/StatusNotifierWatcher", kWatcher, "RegisterStatusNotifierItem",
                                 nullptr, nullptr, "s", busName.c_str());
    }

    static int ownerChanged(sd_bus_message *msg, void *ud, sd_bus_error *) {
        const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
        if (sd_bus_message_read(msg, "sss", &name, &oldOwner, &newOwner) < 0) return 0;
        if (name && !std::strcmp(name, kWatcher) && newOwner && *newOwner) static_cast<Impl *>(ud)->registerWithWatcher();
        return 0;
    }

    // ── the item ──

    static int appendPixmaps(sd_bus_message *reply, const TrayState &s) {
        int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
        for (int size : {24, 48}) {
            if (r < 0) break;
            const std::string px = pixmap(size, s);
            r = sd_bus_message_open_container(reply, 'r', "iiay");
            if (r >= 0) r = sd_bus_message_append(reply, "ii", size, size);
            if (r >= 0) r = sd_bus_message_append_array(reply, 'y', px.data(), px.size());
            if (r >= 0) r = sd_bus_message_close_container(reply);
        }
        if (r >= 0) r = sd_bus_message_close_container(reply);
        return r;
    }

    static int itemProp(sd_bus *, const char *, const char *, const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        const TrayState s = self->snapshot();
        if (!std::strcmp(prop, "Category")) return sd_bus_message_append(reply, "s", "SystemServices");
        if (!std::strcmp(prop, "Id")) return sd_bus_message_append(reply, "s", "stillwater-vault");
        if (!std::strcmp(prop, "Title")) return sd_bus_message_append(reply, "s", s.name.c_str());
        if (!std::strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "Active");
        if (!std::strcmp(prop, "WindowId")) return sd_bus_message_append(reply, "i", 0);
        if (!std::strcmp(prop, "IconName") || !std::strcmp(prop, "OverlayIconName") ||
            !std::strcmp(prop, "AttentionIconName") || !std::strcmp(prop, "IconThemePath") ||
            !std::strcmp(prop, "AttentionMovieName"))
            return sd_bus_message_append(reply, "s", "");
        if (!std::strcmp(prop, "IconPixmap")) return appendPixmaps(reply, s);
        if (!std::strcmp(prop, "OverlayIconPixmap") || !std::strcmp(prop, "AttentionIconPixmap"))
            return sd_bus_message_append(reply, "a(iiay)", 0);
        if (!std::strcmp(prop, "ToolTip")) {
            int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
            if (r >= 0) r = sd_bus_message_append(reply, "s", "");
            if (r >= 0) r = sd_bus_message_append(reply, "a(iiay)", 0);
            if (r >= 0) r = sd_bus_message_append(reply, "ss", s.name.c_str(), statusLine(s).c_str());
            if (r >= 0) r = sd_bus_message_close_container(reply);
            return r;
        }
        if (!std::strcmp(prop, "ItemIsMenu")) return sd_bus_message_append(reply, "b", 0);
        if (!std::strcmp(prop, "Menu")) return sd_bus_message_append(reply, "o", kMenuPath);
        return -EINVAL;
    }

    static int activate(sd_bus_message *msg, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        if (self->snapshot().mounted && self->onOpen) self->onOpen();
        return sd_bus_reply_method_return(msg, "");
    }
    static int ignore(sd_bus_message *msg, void *, sd_bus_error *) { return sd_bus_reply_method_return(msg, ""); }

    // ── the menu ──

    struct Item {
        int id;
        std::string label, type;
        bool enabled = true, visible = true;
    };

    std::vector<Item> items(const TrayState &s) const {
        return {
            {kOpen, "Open " + s.name, "standard", s.mounted, s.mounted},
            {kSep, "", "separator", true, true},
            {kStatus, statusLine(s), "standard", false, true},
            {kLock, "Lock", "standard", s.mounted, s.mounted},
        };
    }

    static int appendProps(sd_bus_message *m, const Item *it, bool root) {
        int r = sd_bus_message_open_container(m, 'a', "{sv}");
        auto prop = [&](const char *key, char t, const void *v) {
            if (r < 0) return;
            r = sd_bus_message_open_container(m, 'e', "sv");
            if (r >= 0) r = sd_bus_message_append(m, "s", key);
            const char sig[2] = {t, 0};
            if (r >= 0) r = sd_bus_message_open_container(m, 'v', sig);
            if (r >= 0) r = sd_bus_message_append_basic(m, t, v);
            if (r >= 0) r = sd_bus_message_close_container(m);
            if (r >= 0) r = sd_bus_message_close_container(m);
        };
        if (root) {
            prop("children-display", 's', "submenu");
        } else {
            if (it->type == "separator") prop("type", 's', "separator");
            else prop("label", 's', it->label.c_str());
            int en = it->enabled, vis = it->visible;
            prop("enabled", 'b', &en);
            prop("visible", 'b', &vis);
        }
        if (r >= 0) r = sd_bus_message_close_container(m);
        return r;
    }

    static int getLayout(sd_bus_message *msg, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        int32_t parent = 0, depth = -1;
        sd_bus_message_read(msg, "ii", &parent, &depth);
        sd_bus_message_skip(msg, "as");
        const auto list = self->items(self->snapshot());
        sd_bus_message *reply = nullptr;
        int r = sd_bus_message_new_method_return(msg, &reply);
        if (r < 0) return r;
        r = sd_bus_message_append(reply, "u", self->revision);
        // (ia{sv}av): the root and, below it, the items.
        auto item = [&](const Item *it, bool root, auto &&self_) -> void {
            if (r < 0) return;
            r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
            if (r >= 0) r = sd_bus_message_append(reply, "i", root ? int32_t(kRoot) : int32_t(it->id));
            if (r >= 0) r = appendProps(reply, it, root);
            if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "v");
            if (root && depth != 0)
                for (const Item &c : list) {
                    if (r < 0) break;
                    r = sd_bus_message_open_container(reply, 'v', "(ia{sv}av)");
                    self_(&c, false, self_);
                    if (r >= 0) r = sd_bus_message_close_container(reply);
                }
            if (r >= 0) r = sd_bus_message_close_container(reply);
            if (r >= 0) r = sd_bus_message_close_container(reply);
        };
        const Item *start = nullptr;
        for (const Item &c : list)
            if (c.id == parent) start = &c;
        item(start, parent == kRoot || !start, item);
        if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
        sd_bus_message_unref(reply);
        return r;
    }

    static int getGroupProperties(sd_bus_message *msg, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        const auto list = self->items(self->snapshot());
        sd_bus_message *reply = nullptr;
        int r = sd_bus_message_new_method_return(msg, &reply);
        if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
        for (const Item &it : list) {
            if (r < 0) break;
            r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
            if (r >= 0) r = sd_bus_message_append(reply, "i", int32_t(it.id));
            if (r >= 0) r = appendProps(reply, &it, false);
            if (r >= 0) r = sd_bus_message_close_container(reply);
        }
        if (r >= 0) r = sd_bus_message_close_container(reply);
        if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
        sd_bus_message_unref(reply);
        return r;
    }

    static int event(sd_bus_message *msg, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        int32_t id = 0;
        const char *what = nullptr;
        sd_bus_message_read(msg, "is", &id, &what);
        if (what && !std::strcmp(what, "clicked")) {
            if (id == kOpen && self->onOpen) self->onOpen();
            if (id == kLock && self->onLock) self->onLock();
        }
        return sd_bus_reply_method_return(msg, "");
    }

    static int eventGroup(sd_bus_message *msg, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        if (sd_bus_message_enter_container(msg, 'a', "(isvu)") >= 0) {
            while (sd_bus_message_enter_container(msg, 'r', "isvu") > 0) {
                int32_t id = 0;
                const char *what = nullptr;
                sd_bus_message_read(msg, "is", &id, &what);
                if (what && !std::strcmp(what, "clicked")) {
                    if (id == kOpen && self->onOpen) self->onOpen();
                    if (id == kLock && self->onLock) self->onLock();
                }
                sd_bus_message_skip(msg, "vu");
                sd_bus_message_exit_container(msg);
            }
            sd_bus_message_exit_container(msg);
        }
        return sd_bus_reply_method_return(msg, "ai", 0);
    }

    static int aboutToShow(sd_bus_message *msg, void *, sd_bus_error *) { return sd_bus_reply_method_return(msg, "b", 0); }
    static int aboutToShowGroup(sd_bus_message *msg, void *, sd_bus_error *) {
        return sd_bus_reply_method_return(msg, "aiai", 0, 0);
    }

    static int menuProp(sd_bus *, const char *, const char *, const char *prop, sd_bus_message *reply, void *, sd_bus_error *) {
        if (!std::strcmp(prop, "Version")) return sd_bus_message_append(reply, "u", 3u);
        if (!std::strcmp(prop, "TextDirection")) return sd_bus_message_append(reply, "s", "ltr");
        if (!std::strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "normal");
        if (!std::strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "as", 0);
        return -EINVAL;
    }

    void emitChanges() {
        sd_bus_emit_signal(bus, kItemPath, kItemIface, "NewIcon", "");
        sd_bus_emit_signal(bus, kItemPath, kItemIface, "NewToolTip", "");
        sd_bus_emit_signal(bus, kItemPath, kItemIface, "NewTitle", "");
        ++revision;
        sd_bus_emit_signal(bus, kMenuPath, kMenuIface, "LayoutUpdated", "ui", revision, 0);
    }

    void run() {
        static const sd_bus_vtable itemTable[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Category", "s", itemProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Id", "s", itemProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Title", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("Status", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("WindowId", "i", itemProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("IconName", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("IconPixmap", "a(iiay)", itemProp, 0, 0),
            SD_BUS_PROPERTY("OverlayIconName", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", itemProp, 0, 0),
            SD_BUS_PROPERTY("AttentionIconName", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", itemProp, 0, 0),
            SD_BUS_PROPERTY("AttentionMovieName", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("IconThemePath", "s", itemProp, 0, 0),
            SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", itemProp, 0, 0),
            SD_BUS_PROPERTY("ItemIsMenu", "b", itemProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Menu", "o", itemProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_METHOD("Activate", "ii", "", activate, 0),
            SD_BUS_METHOD("SecondaryActivate", "ii", "", activate, 0),
            SD_BUS_METHOD("ContextMenu", "ii", "", ignore, 0),
            SD_BUS_METHOD("Scroll", "is", "", ignore, 0),
            SD_BUS_SIGNAL("NewTitle", "", 0),
            SD_BUS_SIGNAL("NewIcon", "", 0),
            SD_BUS_SIGNAL("NewAttentionIcon", "", 0),
            SD_BUS_SIGNAL("NewOverlayIcon", "", 0),
            SD_BUS_SIGNAL("NewToolTip", "", 0),
            SD_BUS_SIGNAL("NewStatus", "s", 0),
            SD_BUS_VTABLE_END,
        };
        static const sd_bus_vtable menuTable[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("Version", "u", menuProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("TextDirection", "s", menuProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Status", "s", menuProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("IconThemePath", "as", menuProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", getLayout, 0),
            SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", getGroupProperties, 0),
            SD_BUS_METHOD("Event", "isvu", "", event, 0),
            SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", eventGroup, 0),
            SD_BUS_METHOD("AboutToShow", "i", "b", aboutToShow, 0),
            SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", aboutToShowGroup, 0),
            SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
            SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
            SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
            SD_BUS_VTABLE_END,
        };
        sd_bus_add_object_vtable(bus, &itemSlot, kItemPath, kItemIface, itemTable, this);
        sd_bus_add_object_vtable(bus, &menuSlot, kMenuPath, kMenuIface, menuTable, this);
        busName = "org.kde.StatusNotifierItem-" + std::to_string(::getpid()) + "-1";
        sd_bus_request_name(bus, busName.c_str(), 0);
        sd_bus_match_signal(bus, &matchSlot, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                            "NameOwnerChanged", ownerChanged, this);
        registerWithWatcher();

        while (!quit) {
            bool changed = false;
            {
                std::lock_guard l(m);
                if (dirty) {
                    changed = !(pending == state);
                    state = pending;
                    dirty = false;
                }
            }
            if (changed) emitChanges();
            while (sd_bus_process(bus, nullptr) > 0) {}
            uint64_t usec = 0;
            sd_bus_get_timeout(bus, &usec);
            int timeoutMs = 1000;
            if (usec != UINT64_MAX) timeoutMs = int(std::min<uint64_t>(usec / 1000 + 1, 1000));
            pollfd pfd[2] = {{sd_bus_get_fd(bus), short(sd_bus_get_events(bus)), 0}, {wakeFd, POLLIN, 0}};
            if (::poll(pfd, 2, timeoutMs) > 0 && (pfd[1].revents & POLLIN)) {
                uint64_t v;
                if (::read(wakeFd, &v, sizeof v) < 0) {}
            }
        }
        sd_bus_slot_unref(matchSlot);
        sd_bus_slot_unref(menuSlot);
        sd_bus_slot_unref(itemSlot);
        sd_bus_release_name(bus, busName.c_str());
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
    }
};

Tray::Tray(std::function<void()> onOpen, std::function<void()> onLock) : d_(std::make_unique<Impl>()) {
    d_->onOpen = std::move(onOpen);
    d_->onLock = std::move(onLock);
}

Tray::~Tray() { stop(); }

bool Tray::start(const TrayState &initial) {
    if (d_->thread.joinable()) return true;
    if (sd_bus_open_user(&d_->bus) < 0 || !d_->bus) return false;
    d_->state = d_->pending = initial;
    d_->wakeFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    d_->thread = std::thread([this] { d_->run(); });
    return true;
}

void Tray::update(const TrayState &s) {
    {
        std::lock_guard l(d_->m);
        if (d_->pending == s && !d_->dirty) return;
        d_->pending = s;
        d_->dirty = true;
    }
    if (d_->wakeFd >= 0) {
        const uint64_t one = 1;
        if (::write(d_->wakeFd, &one, sizeof one) < 0) {}
    }
}

void Tray::stop() {
    if (!d_->thread.joinable()) return;
    d_->quit = true;
    const uint64_t one = 1;
    if (::write(d_->wakeFd, &one, sizeof one) < 0) {}
    d_->thread.join();
    ::close(d_->wakeFd);
    d_->wakeFd = -1;
}

}  // namespace vault
