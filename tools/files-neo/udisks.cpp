#include "udisks.hpp"

#include <cstring>
#include <string>
#include <systemd/sd-bus.h>

namespace files {
namespace {

constexpr const char *kService = "org.freedesktop.UDisks2";
constexpr const char *kManager = "/org/freedesktop/UDisks2";
constexpr const char *kObjectManager = "org.freedesktop.DBus.ObjectManager";

// What automount() needs of one object's interfaces
struct Info {
    bool hasBlock = false, hasFs = false;
    bool system = false, ignore = false, autoHint = true;
    int mounts = 0;
};

// a{sa{sv}}: interface name -> properties
int parseInterfaces(sd_bus_message *m, Info &info) {
    int r = sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
        const char *iface = nullptr;
        if ((r = sd_bus_message_read(m, "s", &iface)) < 0) return r;
        const bool block = !std::strcmp(iface, "org.freedesktop.UDisks2.Block");
        const bool fsys = !std::strcmp(iface, "org.freedesktop.UDisks2.Filesystem");
        info.hasBlock |= block;
        info.hasFs |= fsys;
        if ((r = sd_bus_message_enter_container(m, 'a', "{sv}")) < 0) return r;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *prop = nullptr;
            if ((r = sd_bus_message_read(m, "s", &prop)) < 0) return r;
            bool *flag = nullptr;
            if (block && !std::strcmp(prop, "HintSystem")) flag = &info.system;
            else if (block && !std::strcmp(prop, "HintIgnore")) flag = &info.ignore;
            else if (block && !std::strcmp(prop, "HintAuto")) flag = &info.autoHint;
            if (flag) {
                int b = 0;
                if ((r = sd_bus_message_read(m, "v", "b", &b)) < 0) return r;
                *flag = b != 0;
            } else if (fsys && !std::strcmp(prop, "MountPoints")) {
                // aay: one byte string per mount point
                if ((r = sd_bus_message_enter_container(m, 'v', "aay")) < 0) return r;
                if ((r = sd_bus_message_enter_container(m, 'a', "ay")) < 0) return r;
                while (sd_bus_message_at_end(m, 0) == 0) {
                    if ((r = sd_bus_message_skip(m, "ay")) < 0) return r;
                    ++info.mounts;
                }
                if ((r = sd_bus_message_exit_container(m)) < 0) return r;
                if ((r = sd_bus_message_exit_container(m)) < 0) return r;
            } else if ((r = sd_bus_message_skip(m, "v")) < 0) {
                return r;
            }
            if ((r = sd_bus_message_exit_container(m)) < 0) return r;
        }
        if (r < 0) return r;
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    if (r < 0) return r;
    return sd_bus_message_exit_container(m);
}

struct Ctx {
    sd_bus *bus = nullptr;
    std::function<void()> changed;
};

int onMounted(sd_bus_message *, void *userdata, sd_bus_error *) {
    auto *ctx = static_cast<Ctx *>(userdata);
    if (ctx->changed) ctx->changed();  // the mount table signals too; this covers one that failed
    return 0;
}

void automount(Ctx &ctx, const char *path, const Info &info) {
    if (!info.hasFs || !info.hasBlock || info.system || info.ignore || !info.autoHint || info.mounts > 0) return;
    sd_bus_call_method_async(ctx.bus, nullptr, kService, path, "org.freedesktop.UDisks2.Filesystem", "Mount",
                             onMounted, &ctx, "a{sv}", 0);
}

int onAdded(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto &ctx = *static_cast<Ctx *>(userdata);
    const char *path = nullptr;
    if (sd_bus_message_read(m, "o", &path) < 0) return 0;
    const std::string p = path;  // the message's strings stay valid while it's read
    Info info;
    if (parseInterfaces(m, info) >= 0) automount(ctx, p.c_str(), info);
    return 0;
}

int onManaged(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto &ctx = *static_cast<Ctx *>(userdata);
    if (sd_bus_message_is_method_error(m, nullptr)) return 0;  // no udisks on this machine
    if (sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0) {
        const char *path = nullptr;
        if (sd_bus_message_read(m, "o", &path) < 0) return 0;
        const std::string p = path;
        Info info;
        if (parseInterfaces(m, info) < 0) return 0;
        automount(ctx, p.c_str(), info);
        if (sd_bus_message_exit_container(m) < 0) return 0;
    }
    return 0;
}

}  // namespace

Automounter::Automounter(std::function<void()> changed) : changed_(std::move(changed)) {
    thread_ = std::thread([this] { run(); });
}

Automounter::~Automounter() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();  // sd_bus_wait wakes every 250 ms to look
}

void Automounter::run() {
    Ctx ctx;
    ctx.changed = changed_;
    if (sd_bus_open_system(&ctx.bus) < 0) return;
    sd_bus_match_signal(ctx.bus, nullptr, kService, kManager, kObjectManager, "InterfacesAdded", onAdded, &ctx);
    sd_bus_call_method_async(ctx.bus, nullptr, kService, kManager, kObjectManager, "GetManagedObjects", onManaged, &ctx, "");
    while (!stop_) {
        const int r = sd_bus_process(ctx.bus, nullptr);
        if (r < 0) break;
        if (r > 0) continue;
        if (sd_bus_wait(ctx.bus, 250 * 1000) < 0) break;
    }
    sd_bus_flush_close_unref(ctx.bus);
}

}  // namespace files
