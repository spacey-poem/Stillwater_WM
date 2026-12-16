// "startup": Settings > Startup apps (the shell's StartupApps): a short,
// hand-kept list of apps that may start at login. myshell-autostart.sh does
// the starting; it reads the store's "startup" domain file
// (MYSHELL_STARTUP_<ID>=1 per enabled entry, absent = off). A change applies
// at the next login. To add an entry: kEntries here and a branch in the
// script's start_login_app calls.
//
// State: { entries: [{id,title,description,icon,available,enabled}] }
// DO startup enable <ID> on|off
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

namespace settingsd {

namespace {

struct Entry {
    const char *id, *title, *description, *icon, *executable;
};

constexpr Entry kEntries[] = {
    {"CHROME", "Chrome prelaunch",
     "Loads Chrome's profile in the background shortly after login, so the first window opens quickly. Uses memory while idle.",
     "language", "google-chrome-stable"},
};

class StartupApps : public Service {
public:
    explicit StartupApps(Daemon &d) : Service(d) {}
    const char *name() const override { return "startup"; }

    void start() override {
        d_.store.listen([this](const std::string &dom, const std::string &, const std::string *) {
            if (dom == "startup") changed();
        });
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().beginArr("entries");
        for (const Entry &e : kEntries) {
            j.beginObj().str("id", e.id).str("title", e.title).str("description", e.description).str("icon", e.icon)
                .boolean("available", !findExecutable(e.executable).empty())
                .boolean("enabled", d_.store.get("startup", std::string("MYSHELL_STARTUP_") + e.id, "0") == "1")
                .endObj();
        }
        j.endArr().endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &args, std::string &, std::string &err) override {
        if (verb != "enable") {
            err = "unknown verb (enable <ID> on|off)";
            return false;
        }
        const auto parts = splitOn(args, ' ');
        if (parts.size() != 2) return err = "usage: enable <ID> on|off", false;
        bool known = false;
        for (const Entry &e : kEntries) known = known || parts[0] == e.id;
        if (!known) return err = "no such entry", false;
        // Header comment for a file this creates (myshell-autostart.sh reads it).
        if (const std::string p = pathOf(); !p.empty() && !exists(p))
            writeAtomic(p,"# MyShell startup apps (Settings > Startup apps). Read by myshell-autostart.sh.\n");
        return d_.store.set("startup", "MYSHELL_STARTUP_" + parts[0], parseBool(parts[1], false) ? "1" : "0", &err);
    }

private:
    std::string pathOf() const {
        for (const auto &[n, p] : d_.store.domains())
            if (n == "startup") return p;
        return {};
    }
};

}  // namespace

std::unique_ptr<Service> makeStartupApps(Daemon &d) { return std::make_unique<StartupApps>(d); }

}  // namespace settingsd
