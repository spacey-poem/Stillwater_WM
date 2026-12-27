#include "app.hpp"
#include "picker.hpp"
#include "plugin.hpp"
#include "service.hpp"
#include "spawn.hpp"
#include "version.hpp"

#include "plugins/storage_client.hpp"

#include "ui/kit/icon.hpp"
#include "util/account.hpp"
#include "util/icon_theme_spec.hpp"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

const char *kUsage =
    "Usage: myshell-files-neo [--debug] [FOLDER|FILE|URI ...]\n"
    "       myshell-files-neo --select ITEM [--select ITEM ...] [--details]\n"
    "       myshell-files-neo --service\n"
    "\n"
    "  FOLDER, FILE, URI   a folder opens; a file opens its folder with it selected\n"
    "                      (file:// URIs as a desktop entry's %U gives them); each\n"
    "                      further folder opens a window of its own\n"
    "  --select ITEM       its folder, with these items selected (FileManager1's ShowItems)\n"
    "  --details           with the (first) item's page open\n"
    "  --service           the session's file manager and file picker on D-Bus\n"
    "                      (FileManager1, the portal's FileChooser), windowless\n"
    "  --pick FD           a file picker: the request (picker.hpp) on stdin, the answer\n"
    "                      on FD (the service starts these)\n";

std::string argPath(const std::string &arg) {
    std::string p = arg.rfind("file://", 0) == 0 || arg.rfind("trash:", 0) == 0 ? files::picker::pathFromUri(arg) : arg;
    if (!p.empty() && p[0] != '/' && p[0] != '~') {
        std::error_code ec;
        p = std::filesystem::absolute(p, ec).lexically_normal().string();
    }
    return p;
}

std::string selfExe() {
    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "myshell-files-neo";
    buf[n] = 0;
    return buf;
}

// The app's icon (Icon=myshell-files-neo) is the kit's folder glyph recoloured blue, made
// again on every start so it follows the folder glyph: the user's hicolor copy, which the
// icon lookup finds before the installed one. Rewritten only when it differs.
void refreshAppIcon() {
    const std::string data = stillwater::account::dataHome();
    if (data.empty()) return;
    const std::string svg = stillwater::icons::tintSvgBlue(stillwater::icons::folderSvg());
    const std::string dir = data + "/icons/hicolor/scalable/apps", path = dir + "/myshell-files-neo.svg";
    {
        std::ifstream old(path);
        std::stringstream os;
        os << old.rdbuf();
        if (os.str() == svg) return;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << svg;
        if (!out) return;
    }
    std::filesystem::rename(tmp, path, ec);
}

}  // namespace

int main(int argc, char **argv) {
    files::runThen(argc, argv);  // waits for another app, then says so (spawn.hpp); before anything is this app's
    stillwater::storage::becomeTrusted("files", argc, argv);
    bool debug = false, service = false;
    files::StartOptions opts;
    std::vector<std::string> folders;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--debug") {
            debug = true;
        } else if (arg == "--version" || arg == "-v") {
            std::cout << "myshell-files-neo " << files::version()
                      << " (plugin API v" << files::FilesPlugin::kApiVersion << ")\n";
            return 0;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << kUsage;
            return 0;
        } else if (arg == "--service") {
            service = true;
        } else if (arg == "--details") {
            opts.details = true;
        } else if (arg == "--select" && i + 1 < argc) {
            const std::string p = argPath(argv[++i]);
            if (!p.empty()) opts.select.push_back(p);
        } else if (arg == "--pick" && i + 1 < argc) {
            opts.pickFd = std::atoi(argv[++i]);
            if (opts.pickFd < 0 || fcntl(opts.pickFd, F_GETFD) < 0) {
                std::cerr << "myshell-files-neo: --pick: no such descriptor\n";
                return 2;
            }
            // Never into the apps the window starts
            fcntl(opts.pickFd, F_SETFD, FD_CLOEXEC);
            std::string text;
            char buf[8192];
            ssize_t n;
            while ((n = ::read(0, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
                if (n > 0) text.append(buf, size_t(n));
            files::picker::Request req;
            if (!files::picker::Request::parse(text, &req)) {
                std::cerr << "myshell-files-neo: --pick: no request on stdin\n";
                return 2;
            }
            opts.pick = std::move(req);
        } else if (!arg.empty() && arg[0] != '-') {
            if (files::StackStore::isStackUri(arg)) { folders.push_back(arg); continue; }  // a stack's address (stacks.hpp)
            const std::string p = argPath(arg);
            if (p.empty()) continue;  // another scheme
            struct stat st{};
            if (::stat(files::FsModel::expandHome(p).c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) opts.select.push_back(p);
            else folders.push_back(p);
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            return 2;
        }
    }
    if (!opts.pick) refreshAppIcon();
    if (service) return files::runService(debug);
    if (!opts.pick) {
        if (!folders.empty() && opts.select.empty()) opts.path = folders[0];
        // One window per process: the other folders get theirs
        const std::string self = selfExe();
        for (size_t i = opts.path.empty() ? 0 : 1; i < folders.size(); ++i) files::spawnDetached({self, folders[i]});
    }
    try {
        files::App app(debug, std::move(opts));
        return app.run();
    } catch (const std::exception &e) {
        std::cerr << "myshell-files-neo: " << e.what() << '\n';
        return 1;
    }
}
