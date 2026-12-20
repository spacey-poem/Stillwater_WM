// stillwater-app <package id> <app id> [args...]: runs a package's app part in this process
// (app.hpp). A second start for a package already running hands its app id and args over the
// package's socket and exits 0.
//   stillwater-app <package id> <app id> --files PATH...   hands those files to the app (what Files'
//   menu entries run, docs/plugins.md "Files menu"): each becomes an "opened:<n>" files id for it,
//   readable, with new files allowed beside it (app.cpp's activate does the conversion).
// stillwater-app --precompile: has the compile service prepare the enabled apps (compiled.hpp).
// stillwater-app --install IMAGE [--move]: the system's installer for a package image (installer.hpp).
#include "app.hpp"
#include "compiled.hpp"
#include "installer.hpp"
#include "ext/swr_dl.hpp"
#include "plugins/image.hpp"
#include "plugins/signature.hpp"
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
    if (off == msg.size() && std::find(args.begin(), args.end(), "--offer") != args.end()) {
        // An offer to a stack: the running instance answers on this connection (stacks.cpp);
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

// The package's storage is its publisher's (storage::setPublisher), so what runs here must be what the
// publisher signed. The folder the hosts read is a copy in the person's cache, where any program of
// theirs can write: a signed package's manifest and code are read again and checked against its
// signature, and the code runs from memory that can't change. `wasm`: its path ("" the package's own).
// A system package is root's, file by file. "" or why not.
std::string checkedCode(plugins::Package &pkg, std::string &wasm) {
    namespace img = plugins::image;
    namespace sig = plugins::signature;
    constexpr size_t kMax = 512u << 20;
    const std::string part = pkg.manifest.appPart;
    if (pkg.system || (pkg.preinstalled && pkg.image.empty())) {
        for (const std::string &f : {std::string("manifest.json"), part}) {
            struct stat st{};
            if (::stat((pkg.dir + "/" + f).c_str(), &st) != 0 || st.st_uid != 0 || (st.st_mode & 022)) return {};  // a test's: nobody's
        }
        // A preinstalled one's storage is its signer's, as its updates' will be (they are signed by the same).
        stillwater::storage::setPublisher(pkg.system || pkg.publisher.empty() ? "system" : pkg.publisher);
        return {};
    }
    std::string err, text, manifest, code;
    img::Index idx;
    const bool image = !pkg.image.empty();
    if (image && !img::readIndex(pkg.image, idx, err)) return err;
    auto read = [&](const std::string &name, std::string &out) {
        return image ? img::readMember(pkg.image, idx, name, out, kMax, err) : plugins::readFile(pkg.dir + "/" + name, out, kMax);
    };
    if (image ? !idx.find(sig::kMember) : ::access((pkg.dir + "/" + sig::kMember).c_str(), F_OK) != 0) return {};  // not signed
    sig::Signed s;
    if (!read(sig::kMember, text)) return "can't read its signature";
    if (!sig::parse(text, s, err)) return err;
    auto signedAs = [&](const std::string &name, std::string &out) {
        const sig::File *f = s.find(name);
        return f && read(name, out) && out.size() == f->size && sig::sha256Hex(out.data(), out.size()) == f->sha256;
    };
    if (!signedAs("manifest.json", manifest)) return "its manifest isn't what was signed";
    plugins::Manifest m;
    if (!plugins::parseManifest(manifest, m, err)) return err;
    if (m.id != pkg.manifest.id || m.appPart != part || !signedAs(part, code)) return "its code isn't what was signed";
    const int fd = ::memfd_create("app.wasm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    size_t off = 0;
    while (fd >= 0 && off < code.size()) {
        const ssize_t n = ::write(fd, code.data() + off, code.size() - off);
        if (n <= 0) break;
        off += size_t(n);
    }
    if (fd < 0 || off != code.size() || ::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) return "no memory for its code";
    wasm = "/proc/self/fd/" + std::to_string(fd);  // open as long as the process
    pkg.manifest = std::move(m);
    stillwater::storage::setPublisher(s.key);
    return {};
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
    const std::string pkgId = argv[1], appId = argv[2];
    std::vector<std::string> args(argv + 3, argv + argc);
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
    if (!plugins::validPackageId(pkgId) || !plugins::validLocalId(appId)) return usage();
    std::signal(SIGCHLD, SIG_IGN);  // xdg-open, gtk-launch: nothing to reap
    std::signal(SIGPIPE, SIG_IGN);

    const std::string sock = socketPath(pkgId);
    if (handOver(sock, appId, args)) return 0;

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
    if (const std::string why = checkedCode(pkg, wasm); !why.empty()) return fail(why);
    if (!pkg.manifest.app(appId)) return fail("no app '" + appId + "' in the manifest");
    plugins::EnabledList enabled;
    enabled.load();
    if (!enabled.enabled(pkgId)) return fail("not enabled (Settings > Plugins)");
    const uint32_t perms = pkg.manifest.permissions & enabled.granted(pkgId);
    if (!stillwater::ext::runtimeLoaded()) return fail("no plugin runtime: " + stillwater::ext::runtimeError());

    swapp::useCompiled();

    const int listenFd = listenOn(sock);
    int code = 1;
    try {
        swapp::Display display;
        swapp::App app(display, std::move(pkg), perms);
        app.useWasm(std::move(wasm));
        if (std::find(args.begin(), args.end(), "--offer") != args.end()) {
            // The offer's answers go to stdout and nothing else does: whoever reads them waits for
            // its end, and this process may run on long after (stacks.cpp).
            app.offerReplyFd = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
            if (const int null = ::open("/dev/null", O_WRONLY | O_CLOEXEC); null >= 0) {
                ::dup2(null, STDOUT_FILENO);
                ::close(null);
            }
        }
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
