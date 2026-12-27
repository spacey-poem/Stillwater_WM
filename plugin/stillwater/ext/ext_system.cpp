// The system interface for plugins (sdk/wit/system.wit, docs/plugins.md "Bars that draw their popouts"):
// what the system's own panels show, by part, and what they do. The interface layer reads and acts
// (Env::systemRead, systemAct: glue/system_glue.cpp); here is who may: each part and action needs its
// permission, a confined package, and an action also the person's own input (Instance::allowAct).
#include "ext/ext_system.hpp"

#include "ui/draw_util.hpp"

#include <algorithm>
#include <cstring>

namespace stillwater::ext {

namespace {

// Every action, and what it needs. One that isn't here is refused.
struct Action {
    const char *name;
    uint32_t needs;
};
constexpr uint32_t kSystem = plugins::PermSystemRead | plugins::PermSystemControl, kMedia = plugins::PermMediaRead | plugins::PermSystemControl,
                   kApps = plugins::PermAppsRead | plugins::PermAppsControl, kNotes = plugins::PermNotesRead | plugins::PermSystemControl;
constexpr Action kActions[] = {
    {"volume", kSystem},         {"mute", kSystem},
    {"mic-volume", kSystem},     {"mic-mute", kSystem},
    {"output", kSystem},         {"input", kSystem},
    {"stream-volume", kSystem},  {"stream-mute", kSystem},
    {"wifi", kSystem},           {"wifi-connect", kSystem},
    {"wifi-disconnect", kSystem}, {"bluetooth", kSystem},
    {"device-connect", kSystem}, {"device-disconnect", kSystem},
    {"power-mode", kSystem},     {"brightness", kSystem},
    {"keyboard-light", kSystem}, {"tailscale", kSystem},
    {"play-pause", kMedia},      {"next", kMedia},
    {"previous", kMedia},        {"seek", kMedia},
    {"play-item", kMedia},       {"show-player", kMedia},
    {"settings", plugins::PermSystemControl},
    {"power-menu", plugins::PermSystemControl},
    {"timer-cancel", kSystem},         // a running settings timer of `timers`: its setting goes back  // opens it; what ends the session is the host's card's only
    {"launch", kApps},                 // an app of `apps`
    {"menu-for", kApps},               // `menu` is then about this app of `apps`
    {"menu", plugins::PermAppsControl},  // an item of `menu`
    {"menu-open", plugins::PermAppsControl},  // a submenu of `menu` is about to show
    {"app-menu", plugins::PermMenusControl},        // an item of `app-menu`
    {"app-menu-open", plugins::PermMenusControl},   // a submenu of it is about to show
    {"app-menu-leave", plugins::PermMenusControl},  // and is left
    {"note-open", kNotes},             {"note-action", kNotes},
    {"note-dismiss", kNotes},          {"notes-clear", kNotes},
    {"do-not-disturb", kNotes},
};

void putText(std::string &b, const std::string &s) {
    const uint32_t n = uint32_t(s.size());
    b.append(reinterpret_cast<const char *>(&n), 4);
    b += s;
}

}  // namespace

bool actionAllowed(const Instance &inst, const std::string &action) {
    if (!inst.confined) return false;
    for (const Action &a : kActions)
        if (action == a.name) return (inst.perms & a.needs) == a.needs;
    return false;
}

int32_t systemOp(Instance &inst, std::vector<SystemAct> &acts, uint32_t op, std::string_view in, swr_out *out) {
    if (!inst.confined) return -1;
    Env &env = envOf(inst);
    if (op == SWR_SYSTEM_READ) {
        const uint32_t needs = plugins::systemPartNeeds(in);
        if (!needs || (inst.perms & needs) != needs) return -1;
        std::string b;
        for (const SystemItem &i : env.systemRead(std::string(in))) {
            putText(b, i.id);
            const uint32_t n = uint32_t(std::min<size_t>(i.fields.size(), 32));
            b.append(reinterpret_cast<const char *>(&n), 4);
            for (uint32_t k = 0; k < n; ++k) putText(b, i.fields[k].first), putText(b, i.fields[k].second);
        }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    if (op == SWR_SYSTEM_COVER) {
        if (!(inst.perms & (in.rfind("note:", 0) == 0 ? plugins::PermNotesRead : plugins::PermMediaRead))) return -1;
        const std::string url = env.systemCover(std::string(in));
        if (url.empty()) return -1;
        // The last few, decoded once: a popout asks again each time it opens.
        static std::vector<std::pair<std::string, sk_sp<SkImage>>> kept;
        auto it = std::find_if(kept.begin(), kept.end(), [&](const auto &k) { return k.first == url; });
        if (it == kept.end()) {
            if (kept.size() >= 12) kept.erase(kept.begin());
            kept.emplace_back(url, ui::loadArt(url, 512));
            it = kept.end() - 1;
        }
        const swr_cookie cookie = plugins::draw::giveImage(inst, it->second);
        if (!cookie) return -1;
        const uint32_t size[2] = {uint32_t(it->second->width()), uint32_t(it->second->height())};
        std::string b(reinterpret_cast<const char *>(&cookie), 8);
        b.append(reinterpret_cast<const char *>(size), 8);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    if (op != SWR_SYSTEM_ACT || in.size() < 8) return -1;
    SystemAct a;
    std::memcpy(&a.value, in.data(), 8);
    size_t at = 8;
    if (!plugins::unpackText(in, at, a.action, 32) || !plugins::unpackText(in, at, a.target, 64)) return -1;
    auto refuse = [&](const std::string &why) {
        if (inst.actNoted.size() < 16 && inst.actNoted.insert(a.action + why).second) inst.log(2, "system.act '" + a.action + "' refused: " + why);
        return 0;
    };
    if (!actionAllowed(inst, a.action)) return refuse("no such action, or its permission isn't given");
    if (!inst.takeAct(env.nowMs())) return refuse("no click or key of the person's just before it");
    acts.push_back(std::move(a));  // done after this call: it may be in the middle of a paint
    deferHost(inst);
    return 1;
}

}  // namespace stillwater::ext
