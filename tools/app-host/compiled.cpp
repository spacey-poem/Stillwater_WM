#include "compiled.hpp"
#include "ext/swr_dl.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace swapp {
namespace {
constexpr const char *kDir = "/var/cache/stillwater-wasm";
constexpr const char *kSocket = "/run/stillwater-wasm.sock";
}  // namespace

void useCompiled() { swr_set_compiled_dir({kDir, std::strlen(kDir)}); }

std::string requestCompiled(const std::string &wasmPath) {
    std::ifstream in(wasmPath, std::ios::binary);
    const std::string wasm{std::istreambuf_iterator<char>(in), {}};
    if (!in || wasm.empty()) return "can't read " + wasmPath;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return std::strerror(errno);
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } closer{fd};
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strcpy(a.sun_path, kSocket);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) return std::string("no compile service: ") + std::strerror(errno);
    const timeval most{90, 0};  // the service's own limit
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &most, sizeof most);
    const std::string msg = "COMPILE " + std::to_string(wasm.size()) + "\n" + wasm;
    for (size_t off = 0; off < msg.size();) {
        const ssize_t n = ::send(fd, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;  // it may have said why
        off += size_t(n);
    }
    std::string reply;
    char buf[512];
    while (reply.find('\n') == std::string::npos && reply.size() < 1024) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        reply.append(buf, size_t(n));
    }
    if (reply.rfind("OK ", 0) == 0) return {};
    return reply.empty() ? "the compile service is busy" : reply.substr(0, reply.find('\n'));
}

void requestCompiledLater(const std::string &wasmPath) {
    try {
        std::thread([wasmPath] { requestCompiled(wasmPath); }).detach();
    } catch (const std::exception &) {
    }  // no thread: the next start asks again
}

int precompileEnabled() {
    namespace plugins = stillwater::plugins;
    if (::access(kSocket, F_OK) != 0 || !stillwater::ext::runtimeLoaded()) return 0;
    useCompiled();
    plugins::EnabledList on;
    on.load();
    int failed = 0;
    for (const auto &p : plugins::discover()) {
        if (!p.error.empty() || !on.enabled(p.manifest.id)) continue;
        // Whatever runs it: the interface (a bar), stillwater-app, Files, Settings,
        // autocorrect (a language pack's), stillwater-spatial.
        const plugins::Manifest &m = p.manifest;
        std::set<std::string> parts{m.shellPart, m.appPart, m.imePart, m.correctorPart, m.filesPart, m.archivePart, m.settingsPart, m.spatialPart};
        for (const auto &l : m.languages)
            for (const auto &in : l.inputs) parts.insert(in.imePart), parts.insert(in.autocorrect.corrector);
        parts.erase("");
        for (const std::string &part : parts) {
            const std::string wasm = p.dir + "/" + part;
            if (swr_has_compiled({wasm.data(), wasm.size()})) continue;
            const std::string why = requestCompiled(wasm);
            std::cerr << "stillwater-app: --precompile: " << m.id << "/" << part << ": " << (why.empty() ? "compiled" : why) << '\n';
            failed += !why.empty();
        }
    }
    return failed ? 1 : 0;
}

}  // namespace swapp
