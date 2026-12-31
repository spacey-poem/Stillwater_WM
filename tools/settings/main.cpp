#include "plugins/storage_client.hpp"
#include "app.hpp"
#include "single_instance.hpp"
#include <cstdlib>
#include <iostream>
int main(int argc, char **argv) {
    // To the sealed settings (docs/storage.md): as itself again, with a pass.
    if (!(argc == 2 && std::string(argv[1]) == "--help")) stillwater::storage::becomeTrusted("settings", argc, argv);
    std::string page = "appearance", section; bool debug = false, readOnly = false, pageGiven = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--page" && i + 1 < argc) { page = argv[++i]; pageGiven = true; }
        else if (arg == "--section" && i + 1 < argc) { section = argv[++i]; }
        else if (arg == "--debug") debug = true;
        else if (arg == "--read-only") readOnly = true;
        else if (arg == "--help") {
            std::cout << "stillwater-settings [--page PAGE[#SECTION]] [--section SECTION] [--read-only] [--debug]\n"
                         "One window per account: a second launch shows its page in the running one.\n"
                         "--read-only (an inspection or test run) always opens its own window.\n";
            return 0;
        } else { std::cerr << "Unknown or incomplete option: " << arg << '\n'; return 2; }
    }
    if (!section.empty()) {
        if (!pageGiven) { page = section; pageGiven = true; }
        else if (page.find('#') == std::string::npos) page += "#" + section;
    }
    int instanceFd = -2;
    if (!readOnly) {
        settings::instance::Request req;
        if (pageGiven) req.page = page;
        if (const char *t = std::getenv("XDG_ACTIVATION_TOKEN"); t && *t) req.token = t;
        unsetenv("XDG_ACTIVATION_TOKEN");  // not for the programs this one starts
        instanceFd = settings::instance::claim(req);
        if (instanceFd == -1) return 0;  // the running Settings took it
    }
    try {
        settings::App app(page, debug, readOnly);
        if (instanceFd >= 0) app.setInstanceFd(instanceFd);
        return app.run();
    }
    catch (const std::exception &e) { std::cerr << "myshell-settings: " << e.what() << '\n'; return 1; }
}
