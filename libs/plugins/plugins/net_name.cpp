#include "plugins/net_name.hpp"
#include "plugins/package.hpp"

namespace stillwater::plugins {

NetName netName(const std::string &who) {
    if (who.rfind("app:", 0) != 0) return {"net:stillwater", "Stillwater", "", "preferences-system-network"};
    const std::string id = who.substr(4);
    for (const Package &p : discover())
        if (p.manifest.id == id) return {"plugin:" + id, p.manifest.name.empty() ? id : p.manifest.name, "", "application-x-addon"};
    return {"plugin:" + id, id, "", "application-x-addon"};
}

}  // namespace stillwater::plugins
