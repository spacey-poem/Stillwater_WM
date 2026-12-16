#include "services/notify_daemon.hpp"

#include "services/sdbus.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kName = "org.freedesktop.Notifications";
constexpr const char *kPath = "/org/freedesktop/Notifications";

// At a 'v' holding the spec's image struct (iiibiiay).
bool readImage(sd_bus_message *m, RawImage &img) {
    if (sd_bus_message_enter_container(m, 'v', "(iiibiiay)") < 0) return false;
    bool ok = false;
    if (sd_bus_message_enter_container(m, 'r', "iiibiiay") >= 0) {
        int32_t w = 0, h = 0, stride = 0, bits = 0, ch = 0;
        int alpha = 0;
        sd_bus_message_read(m, "iiibii", &w, &h, &stride, &alpha, &bits, &ch);
        const void *p = nullptr;
        size_t n = 0;
        if (sd_bus_message_read_array(m, 'y', &p, &n) >= 0 && p && n <= (64u << 20)) {
            img.width = w, img.height = h, img.stride = stride, img.alpha = alpha != 0, img.bits = bits, img.channels = ch;
            img.data.assign(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
            ok = true;
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return ok;
}

}  // namespace

// The bus thread's state, the vtable's userdata.
struct DaemonBus {
    NotifyDaemon *d = nullptr;
    sd_bus *bus = nullptr;
    sd_bus_slot *slot = nullptr;

    static int notify(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<DaemonBus *>(ud);
        Note n;
        const char *app = nullptr, *icon = nullptr, *summary = nullptr, *body = nullptr;
        uint32_t replaces = 0;
        int32_t expire = -1;
        if (sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body) < 0) return -EINVAL;
        n.appName = app && *app ? app : "Application";
        n.appIcon = icon ? icon : "";
        n.summary = summary ? summary : "";
        n.body = body ? body : "";
        // actions: alternating key / text
        if (sd_bus_message_enter_container(m, 'a', "s") < 0) return -EINVAL;
        const char *s = nullptr;
        std::vector<std::string> flat;
        while (sd_bus_message_read_basic(m, 's', &s) > 0) flat.push_back(s ? s : "");
        sd_bus_message_exit_container(m);
        for (size_t i = 0; i + 1 < flat.size(); i += 2) n.actions.push_back({flat[i], flat[i + 1]});
        // hints
        sdbus::forEachEntry(m, [&](const char *name, sd_bus_message *mm) {
            const std::string k = name;
            if (k == "image-data" || k == "image_data" || k == "icon_data") {
                RawImage img;
                if (readImage(mm, img) && (!n.image.valid() || k == "image-data")) n.image = std::move(img);
                return;
            }
            sdbus::Var v;
            sdbus::readVar(mm, v);
            if (k == "urgency") n.urgency = int(v.i) < 0 ? 0 : int(v.i) > 2 ? 2 : int(v.i);
            else if (k == "category") n.category = v.s;
            else if (k == "image-path" || k == "image_path") n.imagePath = v.s;
            else if (k == "sound-file") n.soundFile = v.s;
            else if (k == "sound-name") n.soundName = v.s;
            else if (k == "suppress-sound") n.suppressSound = v.b();
            else if (k == "transient") n.transient = v.b();
            else if (k == "resident") n.resident = v.b();
            else if (k == "desktop-entry") n.desktopEntry = v.s;
        });
        if (sd_bus_message_read_basic(m, 'i', &expire) < 0) return -EINVAL;
        n.expire = expire;
        {
            std::lock_guard lock(self->d->mu_);
            if (replaces != 0 && self->d->alive_.count(replaces)) n.id = replaces, n.replaces = true;
            else n.id = ++self->d->next_;
            self->d->alive_.insert(n.id);
            DaemonEvent e;
            e.kind = DaemonEvent::Notify;
            e.note = n;
            self->d->in_.push_back(std::move(e));
        }
        self->d->poke();
        return sd_bus_reply_method_return(m, "u", n.id);
    }

    static int close(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<DaemonBus *>(ud);
        uint32_t id = 0;
        if (sd_bus_message_read(m, "u", &id) < 0) return -EINVAL;
        {
            std::lock_guard lock(self->d->mu_);
            DaemonEvent e;
            e.kind = DaemonEvent::Close;
            e.id = id;
            self->d->in_.push_back(std::move(e));
        }
        self->d->poke();
        return sd_bus_reply_method_return(m, "");
    }

    static int caps(sd_bus_message *m, void *, sd_bus_error *) {
        // "persistence" and "body-images" are claimed by the Qt daemon too.
        return sd_bus_reply_method_return(m, "as", 8, "actions", "body", "body-hyperlinks", "body-images", "body-markup", "icon-static",
                                          "persistence", "sound");
    }

    static int info(sd_bus_message *m, void *, sd_bus_error *) {
        return sd_bus_reply_method_return(m, "ssss", "MyShellNotificationDaemon", "MyShell", "1.0", "1.2");
    }
};

namespace {
const sd_bus_vtable kVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_ARGS("Notify",
                            SD_BUS_ARGS("s", app_name, "u", replaces_id, "s", app_icon, "s", summary, "s", body, "as", actions, "a{sv}", hints,
                                        "i", expire_timeout),
                            SD_BUS_RESULT("u", id), DaemonBus::notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("CloseNotification", SD_BUS_ARGS("u", id), SD_BUS_NO_RESULT, DaemonBus::close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("GetCapabilities", SD_BUS_NO_ARGS, SD_BUS_RESULT("as", capabilities), DaemonBus::caps, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("GetServerInformation", SD_BUS_NO_ARGS,
                            SD_BUS_RESULT("s", name, "s", vendor, "s", version, "s", spec_version), DaemonBus::info,
                            SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL_WITH_NAMES("NotificationClosed", "uu", SD_BUS_PARAM(id) SD_BUS_PARAM(reason), 0),
    SD_BUS_SIGNAL_WITH_NAMES("ActionInvoked", "us", SD_BUS_PARAM(id) SD_BUS_PARAM(action_key), 0),
    SD_BUS_VTABLE_END};
}  // namespace

uint32_t NotifyDaemon::reserveId() {
    std::lock_guard lock(mu_);
    const uint32_t id = ++next_;
    alive_.insert(id);
    return id;
}

bool NotifyDaemon::start(uint32_t lastId) {
    if (thread_.joinable()) return true;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || wake_ < 0) {
        stop();
        return false;
    }
    if (lastId > next_) next_ = lastId;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void NotifyDaemon::stop() {
    quit_ = true;
    wake();
    if (thread_.joinable()) thread_.join();
    registered_ = false;
    for (int *f : {&notify_, &wake_})
        if (*f >= 0) close(*f), *f = -1;
}

void NotifyDaemon::wake() {
    if (wake_ < 0) return;
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void NotifyDaemon::poke() {
    if (notify_ < 0) return;
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

std::vector<DaemonEvent> NotifyDaemon::take() {
    uint64_t n = 0;
    (void)!read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    std::vector<DaemonEvent> out;
    out.swap(in_);
    return out;
}

void NotifyDaemon::remember(uint32_t id) {
    std::lock_guard lock(mu_);
    alive_.insert(id);
}

void NotifyDaemon::forget(uint32_t id) {
    std::lock_guard lock(mu_);
    alive_.erase(id);
}

void NotifyDaemon::closed(uint32_t id, uint32_t reason) {
    {
        std::lock_guard lock(mu_);
        out_.push_back({false, id, reason, {}});
    }
    wake();
}

void NotifyDaemon::actionInvoked(uint32_t id, const std::string &key) {
    {
        std::lock_guard lock(mu_);
        out_.push_back({true, id, 0, key});
    }
    wake();
}

void NotifyDaemon::run() {
    DaemonBus b;
    b.d = this;
    if (sd_bus_open_user(&b.bus) < 0 || !b.bus) return;
    if (sd_bus_add_object_vtable(b.bus, &b.slot, kPath, kName, kVtable, &b) >= 0 &&
        sd_bus_request_name(b.bus, kName, 0) >= 0)
        registered_ = true;
    auto lastTry = std::chrono::steady_clock::now();
    while (!quit_) {
        // Another daemon may hold the name (the shell's, until it is gone): ask again now and then.
        if (!registered_ && std::chrono::steady_clock::now() - lastTry > std::chrono::seconds(5)) {
            lastTry = std::chrono::steady_clock::now();
            if (sd_bus_request_name(b.bus, kName, 0) >= 0) registered_ = true;
        }
        std::vector<Out> out;
        {
            std::lock_guard lock(mu_);
            out.swap(out_);
        }
        for (const Out &o : out) {
            if (o.isAction) sd_bus_emit_signal(b.bus, kPath, kName, "ActionInvoked", "us", o.id, o.key.c_str());
            else sd_bus_emit_signal(b.bus, kPath, kName, "NotificationClosed", "uu", o.id, o.reason);
        }
        while (sd_bus_process(b.bus, nullptr) > 0) {}
        uint64_t t = UINT64_MAX;
        sd_bus_get_timeout(b.bus, &t);
        pollfd fds[2] = {{sd_bus_get_fd(b.bus), short(sd_bus_get_events(b.bus)), 0}, {wake_, POLLIN, 0}};
        poll(fds, 2, 1000);
        if (fds[1].revents & POLLIN) {
            uint64_t v = 0;
            (void)!read(wake_, &v, sizeof v);
        }
    }
    sd_bus_slot_unref(b.slot);
    sd_bus_flush_close_unref(b.bus);
}

}  // namespace stillwater::svc
