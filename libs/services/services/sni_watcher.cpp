#include "services/sni_watcher.hpp"

#include "services/sdbus.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <vector>

namespace stillwater::svc {

namespace {

constexpr const char *kWatcherName = "org.kde.StatusNotifierWatcher";
constexpr const char *kWatcherPath = "/StatusNotifierWatcher";
constexpr const char *kWatcherIface = "org.kde.StatusNotifierWatcher";
constexpr const char *kItemIface = "org.kde.StatusNotifierItem";

// At a 'v' holding a(iiay): list of ARGB32 pixmaps.
void readPixmaps(sd_bus_message *m, std::vector<SniPixmap> &out) {
    out.clear();
    if (sd_bus_message_enter_container(m, 'v', "a(iiay)") < 0) return;
    if (sd_bus_message_enter_container(m, 'a', "(iiay)") >= 0) {
        while (sd_bus_message_enter_container(m, 'r', "iiay") > 0) {
            int32_t w = 0, h = 0;
            sd_bus_message_read(m, "ii", &w, &h);
            const void *p = nullptr;
            size_t n = 0;
            if (sd_bus_message_read_array(m, 'y', &p, &n) >= 0 && p && w > 0 && h > 0 && n >= size_t(w) * size_t(h) * 4 && n <= (16u << 20)) {
                SniPixmap pm;
                pm.width = w;
                pm.height = h;
                pm.argb.assign(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
                out.push_back(std::move(pm));
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

// At a 'v' holding (sa(iiay)ss): ToolTip struct.
void readToolTip(sd_bus_message *m, std::string &title, std::string &body) {
    title.clear();
    body.clear();
    if (sd_bus_message_enter_container(m, 'v', "(sa(iiay)ss)") < 0) return;
    if (sd_bus_message_enter_container(m, 'r', "sa(iiay)ss") >= 0) {
        const char *icon = nullptr;
        sd_bus_message_read_basic(m, 's', &icon);
        sd_bus_message_skip(m, "a(iiay)");
        const char *t = nullptr, *b = nullptr;
        sd_bus_message_read(m, "ss", &t, &b);
        if (t) title = t;
        if (b) body = b;
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

}  // namespace

struct SniBus {
    struct Entry {
        SniItem item;
        std::vector<sd_bus_slot *> signalSlots;
    };

    struct RefreshCtx {
        SniBus *bus = nullptr;
        std::string key;
    };

    SniWatcher *w = nullptr;
    sd_bus *bus = nullptr;
    sd_bus_slot *watcherSlot = nullptr;
    sd_bus_slot *ownerSlot = nullptr;
    std::vector<std::unique_ptr<Entry>> entries;

    ~SniBus() {
        for (auto &e : entries) {
            for (sd_bus_slot *s : e->signalSlots) sd_bus_slot_unref(s);
        }
        if (ownerSlot) sd_bus_slot_unref(ownerSlot);
        if (watcherSlot) sd_bus_slot_unref(watcherSlot);
    }

    Entry *find(const std::string &key) {
        for (auto &e : entries) {
            if (e->item.key == key) return e.get();
        }
        return nullptr;
    }

    void publish() {
        std::vector<SniItem> snap;
        snap.reserve(entries.size());
        for (const auto &e : entries) {
            if (e->item.ready) snap.push_back(e->item);
        }
        {
            std::lock_guard<std::mutex> lk(w->mu_);
            if (w->shared_ == snap) return;
            w->shared_ = std::move(snap);
            w->changed_ = true;
        }
        w->poke();
    }

    void refreshItem(const std::string &key) {
        Entry *e = find(key);
        if (!e || !bus) return;
        auto *ctx = new RefreshCtx{this, key};
        const int r = sd_bus_call_method_async(
            bus, nullptr,
            e->item.service.c_str(), e->item.path.c_str(),
            "org.freedesktop.DBus.Properties", "GetAll",
            onGetAll, ctx, "s", kItemIface);
        if (r < 0) delete ctx;
    }

    static int onGetAll(sd_bus_message *m, void *ud, sd_bus_error *) {
        std::unique_ptr<RefreshCtx> ctx(static_cast<RefreshCtx *>(ud));
        if (!ctx->bus || !m || sd_bus_message_is_method_error(m, nullptr)) return 0;
        Entry *e = ctx->bus->find(ctx->key);
        if (!e) return 0;

        SniItem next;
        next.key = e->item.key;
        next.service = e->item.service;
        next.path = e->item.path;
        next.ready = true;

        sdbus::forEachEntry(m, [&](const char *name, sd_bus_message *mm) {
            if (!std::strcmp(name, "IconPixmap")) {
                readPixmaps(mm, next.iconPixmap);
                return;
            }
            if (!std::strcmp(name, "AttentionIconPixmap")) {
                readPixmaps(mm, next.attentionIconPixmap);
                return;
            }
            if (!std::strcmp(name, "ToolTip")) {
                readToolTip(mm, next.toolTipTitle, next.toolTipBody);
                return;
            }
            sdbus::Var v;
            sdbus::readVar(mm, v);
            if (!std::strcmp(name, "Id")) next.id = v.s;
            else if (!std::strcmp(name, "Title")) next.title = v.s;
            else if (!std::strcmp(name, "Category")) next.category = v.s;
            else if (!std::strcmp(name, "Status") && !v.s.empty()) next.status = v.s;
            else if (!std::strcmp(name, "IconName")) next.iconName = v.s;
            else if (!std::strcmp(name, "AttentionIconName")) next.attentionIconName = v.s;
            else if (!std::strcmp(name, "OverlayIconName")) next.overlayIconName = v.s;
            else if (!std::strcmp(name, "IconThemePath")) next.iconThemePath = v.s;
            else if (!std::strcmp(name, "Menu")) next.menuPath = v.s;
            else if (!std::strcmp(name, "ItemIsMenu")) next.itemIsMenu = v.b();
        });

        e->item = std::move(next);
        ctx->bus->publish();
        return 0;
    }

    static int onItemSignal(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *ctx = static_cast<RefreshCtx *>(ud);
        if (ctx && ctx->bus) ctx->bus->refreshItem(ctx->key);
        (void)m;
        return 0;
    }

    static void freeRefreshCtx(void *ud) {
        delete static_cast<RefreshCtx *>(ud);
    }

    void addItem(const std::string &service, const std::string &path) {
        if (service.empty() || path.empty()) return;
        const std::string key = service + path;
        if (find(key)) {
            refreshItem(key);
            return;
        }
        auto e = std::make_unique<Entry>();
        e->item.key = key;
        e->item.service = service;
        e->item.path = path;

        static const char *kSignals[] = {
            "NewIcon", "NewAttentionIcon", "NewOverlayIcon",
            "NewStatus", "NewTitle", "NewToolTip",
        };
        for (const char *sig : kSignals) {
            const std::string rule = "type='signal',sender='" + service + "',path='" + path +
                                     "',interface='" + kItemIface + "',member='" + sig + "'";
            sd_bus_slot *slot = nullptr;
            auto *ctx = new RefreshCtx{this, key};
            if (sd_bus_add_match_async(bus, &slot, rule.c_str(), onItemSignal, nullptr, ctx) >= 0 && slot) {
                sd_bus_slot_set_destroy_callback(slot, freeRefreshCtx);
                e->signalSlots.push_back(slot);
            } else {
                delete ctx;
            }
        }
        entries.push_back(std::move(e));
        sd_bus_emit_signal(bus, kWatcherPath, kWatcherIface, "StatusNotifierItemRegistered", "s", key.c_str());
        refreshItem(key);
    }

    void removeService(const std::string &service) {
        bool removed = false;
        for (auto it = entries.begin(); it != entries.end();) {
            if ((*it)->item.service == service) {
                const std::string key = (*it)->item.key;
                for (sd_bus_slot *s : (*it)->signalSlots) sd_bus_slot_unref(s);
                it = entries.erase(it);
                sd_bus_emit_signal(bus, kWatcherPath, kWatcherIface, "StatusNotifierItemUnregistered", "s", key.c_str());
                removed = true;
            } else {
                ++it;
            }
        }
        if (removed) publish();
    }

    static int registerItem(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<SniBus *>(ud);
        const char *arg = nullptr;
        if (sd_bus_message_read(m, "s", &arg) < 0) return -EINVAL;
        std::string s = arg ? arg : "";
        std::string service, path;
        if (!s.empty() && s[0] == '/') {
            const char *sender = sd_bus_message_get_sender(m);
            service = sender ? sender : "";
            path = s;
        } else {
            service = s;
            path = "/StatusNotifierItem";
        }
        self->addItem(service, path);
        return sd_bus_reply_method_return(m, "");
    }

    static int registerHost(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<SniBus *>(ud);
        const char *service = nullptr;
        if (sd_bus_message_read(m, "s", &service) < 0) return -EINVAL;
        sd_bus_emit_signal(self->bus, kWatcherPath, kWatcherIface, "StatusNotifierHostRegistered", "");
        return sd_bus_reply_method_return(m, "");
    }

    static int getItems(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<SniBus *>(ud);
        sd_bus_message_open_container(reply, 'a', "s");
        for (const auto &e : self->entries) {
            sd_bus_message_append_basic(reply, 's', e->item.key.c_str());
        }
        sd_bus_message_close_container(reply);
        return 1;
    }

    static int getHostRegistered(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        const int b = 1;
        return sd_bus_message_append_basic(reply, 'b', &b);
    }

    static int getProtocolVersion(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        const int32_t v = 0;
        return sd_bus_message_append_basic(reply, 'i', &v);
    }

    static int onNameOwnerChanged(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<SniBus *>(ud);
        const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
        if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) >= 0 && name && (!newOwner || !*newOwner)) {
            self->removeService(name);
        }
        return 0;
    }
};

static const sd_bus_vtable kWatcherVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", SniBus::registerItem, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", SniBus::registerHost, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", SniBus::getItems, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", SniBus::getHostRegistered, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ProtocolVersion", "i", SniBus::getProtocolVersion, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_VTABLE_END,
};

bool SniWatcher::start() {
    if (thread_.joinable()) return true;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || wake_ < 0) {
        if (notify_ >= 0) close(notify_), notify_ = -1;
        if (wake_ >= 0) close(wake_), wake_ = -1;
        return false;
    }
    quit_ = false;
    thread_ = std::thread(&SniWatcher::run, this);
    return true;
}

void SniWatcher::stop() {
    quit_ = true;
    wake();
    if (thread_.joinable()) thread_.join();
    if (notify_ >= 0) close(notify_), notify_ = -1;
    if (wake_ >= 0) close(wake_), wake_ = -1;
}

void SniWatcher::wake() {
    if (wake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(wake_, &one, sizeof(one));
    }
}

void SniWatcher::poke() {
    if (notify_ >= 0) {
        const uint64_t one = 1;
        (void)!write(notify_, &one, sizeof(one));
    }
}

bool SniWatcher::take(std::vector<SniItem> &out) {
    uint64_t v = 0;
    while (read(notify_, &v, sizeof(v)) > 0) {}
    std::lock_guard<std::mutex> lk(mu_);
    if (!changed_) return false;
    out = shared_;
    changed_ = false;
    return true;
}

void SniWatcher::post(Cmd cmd) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cmds_.push_back(std::move(cmd));
    }
    wake();
}

void SniWatcher::activate(const std::string &key, int x, int y) {
    post({Cmd::Activate, key, x, y, 0, {}});
}

void SniWatcher::secondaryActivate(const std::string &key, int x, int y) {
    post({Cmd::SecondaryActivate, key, x, y, 0, {}});
}

void SniWatcher::contextMenu(const std::string &key, int x, int y) {
    post({Cmd::ContextMenu, key, x, y, 0, {}});
}

void SniWatcher::scroll(const std::string &key, int delta, const std::string &orientation) {
    post({Cmd::Scroll, key, 0, 0, delta, orientation});
}

void SniWatcher::run() {
    sd_bus *bus = nullptr;
    if (sd_bus_open_user(&bus) < 0 || !bus) return;

    SniBus state;
    state.w = this;
    state.bus = bus;

    if (sd_bus_add_object_vtable(bus, &state.watcherSlot, kWatcherPath, kWatcherIface, kWatcherVtable, &state) >= 0) {
        sd_bus_add_match(
            bus, &state.ownerSlot,
            "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
            "interface='org.freedesktop.DBus',member='NameOwnerChanged'",
            SniBus::onNameOwnerChanged, &state);
        if (sd_bus_request_name(bus, kWatcherName, SD_BUS_NAME_ALLOW_REPLACEMENT | SD_BUS_NAME_REPLACE_EXISTING) >= 0) {
            registered_ = true;
        }
    }

    while (!quit_) {
        while (sd_bus_process(bus, nullptr) > 0) {}

        std::vector<Cmd> cmds;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cmds.swap(cmds_);
        }
        for (const Cmd &c : cmds) {
            SniBus::Entry *e = state.find(c.key);
            if (!e) continue;
            const char *srv = e->item.service.c_str();
            const char *pth = e->item.path.c_str();
            switch (c.kind) {
            case Cmd::Activate:
                sd_bus_call_method_async(bus, nullptr, srv, pth, kItemIface, "Activate", nullptr, nullptr, "ii", int32_t(c.x), int32_t(c.y));
                break;
            case Cmd::SecondaryActivate:
                sd_bus_call_method_async(bus, nullptr, srv, pth, kItemIface, "SecondaryActivate", nullptr, nullptr, "ii", int32_t(c.x), int32_t(c.y));
                break;
            case Cmd::ContextMenu:
                sd_bus_call_method_async(bus, nullptr, srv, pth, kItemIface, "ContextMenu", nullptr, nullptr, "ii", int32_t(c.x), int32_t(c.y));
                break;
            case Cmd::Scroll:
                sd_bus_call_method_async(bus, nullptr, srv, pth, kItemIface, "Scroll", nullptr, nullptr, "is", int32_t(c.delta), c.orientation.c_str());
                break;
            }
        }

        const int bfd = sd_bus_get_fd(bus);
        const int ev = sd_bus_get_events(bus);
        uint64_t usec = 0;
        sd_bus_get_timeout(bus, &usec);
        int timeoutMs = -1;
        if (usec != UINT64_MAX) {
            timeoutMs = int(std::min<uint64_t>(usec / 1000, 60000));
        }
        pollfd pfd[2] = {
            {bfd, short((ev & POLLIN ? POLLIN : 0) | (ev & POLLOUT ? POLLOUT : 0)), 0},
            {wake_, POLLIN, 0},
        };
        if (poll(pfd, 2, timeoutMs) > 0 && (pfd[1].revents & POLLIN)) {
            uint64_t v = 0;
            while (read(wake_, &v, sizeof(v)) > 0) {}
        }
    }

    if (registered_) {
        sd_bus_release_name(bus, kWatcherName);
        registered_ = false;
    }
    sd_bus_unref(bus);
}

}  // namespace stillwater::svc
