// stillwater-app <package id> <app id> [args...]: runs a package's app part in this process
// (app.hpp). A second start for a package already running hands its app id and args over the
// package's socket and exits 0.
//   stillwater-app <package id> <app id> --files PATH...   hands those files to the app (what Files'
//   menu entries run, docs/plugins.md "Files menu"): each becomes an "opened:<n>" files id for it,
//   readable, with new files allowed beside it (app.cpp's activate does the conversion).
// stillwater-app --service <package id>: its background run (manifest "background"), started by the interface
//   layer (plugin/stillwater/ext/ext_background.*): no window. Exits 75 when the package's app runs already
//   (it has the run now), 76 to be started again; SIGUSR1: end once no window is open.
// stillwater-app --precompile: has the compile service prepare the enabled apps (compiled.hpp).
// stillwater-app --install IMAGE [--move]: the system's installer for a package image (installer.hpp).
#include "app.hpp"
#include "compiled.hpp"
#include "installer.hpp"
#include "outside.hpp"
#include "ext/swr_dl.hpp"
#include "plugins/checked_code.hpp"
#include "plugins/storage_client.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace plugins = stillwater::plugins;

namespace {

std::string socketPath(const std::string &pkg) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return {};
    const std::string dir = std::string(rt) + "/stillwater";
    ::mkdir(dir.c_str(), 0700);
    return dir + "/app-" + pkg + ".sock";
}

bool fillAddr(sockaddr_un &a, const std::string &path) {
    if (path.empty() || path.size() >= sizeof a.sun_path) return false;
    a = {};
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}

// An offer to a stack, or word of an item of one that is edited elsewhere: for a running app only, as
// its stacks are gone with it. It is answered on stdout.
bool forStack(const std::vector<std::string> &args) {
    return std::find(args.begin(), args.end(), "--offer") != args.end() || (!args.empty() && args[0] == "--stack");
}

// Hands the start over to a running instance; true if one took it.
bool handOver(const std::string &path, const std::string &appId, const std::vector<std::string> &args) {
    sockaddr_un a;
    if (!fillAddr(a, path)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        ::close(fd);
        return false;
    }
    std::string msg = appId;
    for (const auto &s : args) msg += '\0' + s;
    size_t off = 0;
    while (off < msg.size()) {
        const ssize_t n = ::write(fd, msg.data() + off, msg.size() - off);
        if (n <= 0) break;
        off += size_t(n);
    }
    if (off == msg.size() && forStack(args)) {
        // The running instance answers on this connection (stacks.cpp);
        // pass its answers on to our stdout. It replies within 30 s; 35 s is the most we wait.
        ::shutdown(fd, SHUT_WR);
        char buf[4096];
        for (int left = 35000; left > 0; left -= 100) {
            pollfd pf{fd, POLLIN, 0};
            const int r = ::poll(&pf, 1, 100);
            if (r < 0 && errno != EINTR) break;
            if (r <= 0) continue;
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n <= 0) break;
            if (::write(STDOUT_FILENO, buf, size_t(n)) < 0) break;
        }
    }
    ::close(fd);
    return off == msg.size();
}

// This instance's socket (a stale one from a crash is replaced); -1 without one (still runs).
int listenOn(const std::string &path) {
    sockaddr_un a;
    if (!fillAddr(a, path)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    ::unlink(path.c_str());  // handOver failed: nobody is listening on it
    if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return -1;
    }
    ::chmod(path.c_str(), 0600);
    return fd;
}

int usage() {
    std::cerr << "usage: stillwater-app <package id> <app id> [args...]\n"
                 "       stillwater-app --install IMAGE [--move]\n";
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    stillwater::storage::becomeTrusted("app", argc, argv);
    if (argc >= 3 && !std::strcmp(argv[1], "--install") && (argc == 3 || (argc == 4 && !std::strcmp(argv[3], "--move")))) {
        std::signal(SIGCHLD, SIG_IGN);
        try {
            swapp::Display display;
            return swapp::runInstaller(display, argv[2], argc == 4);
        } catch (const std::exception &e) {
            std::cerr << "stillwater-app: --install: " << e.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && !std::strcmp(argv[1], "--precompile")) return swapp::precompileEnabled();
    if (argc < 3) return usage();
    const bool service = !std::strcmp(argv[1], "--service");
    if (service && argc != 3) return usage();
    const std::string pkgId = service ? argv[2] : argv[1];
    std::string appId = service ? "" : argv[2];
    std::vector<std::string> args(argv + 3, argv + argc);
    if (service) {
        args = {"--background"};
        struct sigaction sa{};  // no SA_RESTART: it wakes the loop's poll
        sa.sa_handler = [](int) { swapp::App::leaveAsked = 1; };
        ::sigaction(SIGUSR1, &sa, nullptr);
    }
    // Paths after --files, made absolute here: a running instance may be in another folder.
    bool files = false;
    for (auto &a : args) {
        if (a == "--files") files = true;
        else if (files && !a.empty() && a[0] != '/')
            if (char *real = ::realpath(a.c_str(), nullptr)) {
                a = real;
                std::free(real);
            }
    }
    if (!plugins::validPackageId(pkgId) || (!service && !plugins::validLocalId(appId))) return usage();
    std::signal(SIGCHLD, SIG_IGN);  // xdg-open, gtk-launch: nothing to reap
    std::signal(SIGPIPE, SIG_IGN);

    const std::string sock = socketPath(pkgId);
    if (handOver(sock, appId, args)) return service ? 75 : 0;
    if (forStack(args)) {
        const auto files = std::find(args.begin(), args.end(), "--files");
        for (long i = 0, n = files == args.end() ? 1 : args.end() - files - 1; i < n; ++i)
            std::cout << (files == args.end() ? "0" : std::to_string(i) + "\t0") << "\tThe app has been closed\n";
        return 0;
    }

    plugins::Package pkg;
    bool found = false;
    for (auto &p : plugins::discover())
        if (p.manifest.id == pkgId) pkg = std::move(p), found = true;
    auto fail = [&](const std::string &why) {
        std::cerr << "stillwater-app: " << pkgId << ": " << why << '\n';
        return 1;
    };
    if (!found) return fail("no such package");
    if (!pkg.error.empty()) return fail(pkg.error);
    if (pkg.manifest.appPart.empty()) return fail("the package has no app part");
    std::string wasm;
    {  // the package's storage is its publisher's, so what runs must be what the publisher signed
        std::string publisher;
        if (const std::string why = plugins::checkedCode(pkg, &plugins::Manifest::appPart, wasm, publisher); !why.empty()) return fail(why);
        if (!publisher.empty()) stillwater::storage::setPublisher(publisher);
    }
    if (service && !pkg.manifest.background) return fail("its manifest has no \"background\"");
    if (service && !pkg.manifest.apps.empty()) appId = pkg.manifest.apps.front().id;
    if (!service && !pkg.manifest.app(appId)) return fail("no app '" + appId + "' in the manifest");
    plugins::EnabledList enabled;
    enabled.load();
    if (!enabled.enabled(pkgId)) return fail("not enabled (Settings > Plugins)");
    if (enabled.classChanged(pkg)) {
        const std::string was = enabled.pluginClass(pkgId);
        const std::string now = plugins::packageClass(pkg.manifest, pkg.system);
        return fail("plugin class changed (" + was + " -> " + now + "): open Settings > Plugins to wipe its storage and continue, or remove it and preserve its storage");
    }
    if (enabled.pluginClass(pkgId).empty()) {
        const std::string cls = plugins::packageClass(pkg.manifest, pkg.system);
        if (!cls.empty()) enabled.setPluginClass(pkgId, cls), enabled.save();
    }
    const uint32_t perms = pkg.manifest.permissions & enabled.granted(pkgId);
    if (!stillwater::ext::runtimeLoaded()) return fail("no plugin runtime: " + stillwater::ext::runtimeError());

    swapp::useCompiled();

    swapp::Outside outside(pkg.manifest, perms);
    // The system's video player plays each app's stream the way that app says (its own proxy): this process stays outside.
    // Nor does it listen: D-Bus starts it, and the name on the bus says that it is there.
    const bool film = pkg.system && plugins::videoWindow(pkg.manifest.apps);
    const std::string network = film ? "the system's (the video player)" : outside.confine();  // before the first thread

    const int listenFd = film ? -1 : listenOn(sock);
    int code = 1;
    try {
        swapp::Display display;
        if (!service) display.gpu();  // now, as it will be needed: a failure says so before the app runs
        swapp::App app(display, std::move(pkg), perms, outside);
        app.log(1, "network: " + network);
        app.useWasm(std::move(wasm));
        app.currentApp = appId;  // known before init: what the app publishes there (stacks) names it
        if (const std::string why = app.load(); !why.empty()) {
            code = fail(why);
        } else if (!app.activate(appId, args)) {
            code = 1;
        } else {
            code = app.run(listenFd);
        }
    } catch (const std::exception &e) {
        code = fail(e.what());
    }
    if (listenFd >= 0) {
        ::close(listenFd);
        ::unlink(sock.c_str());
    }
    return code;
}
