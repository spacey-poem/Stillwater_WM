#include "sealed_settings.hpp"
#include "storage_client.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::sealed {
namespace {

bool devMode() {
    const char *d = std::getenv("STILLWATER_STORAGE_DIR");
    return d && *d == '/';
}

// The whole answer. False: there is no service (or an old one), the plain file is it.
bool ask(const std::string &verb, const std::string &name, const std::string &text, std::string &said, int timeoutMs) {
    said.clear();
    if (devMode()) return false;
    const std::string path = storage::socketPath(), req = verb + " " + name + "\n" + storage::passText() + "\n" + text;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return true;
    const timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        const bool none = errno == ENOENT;  // refused: it is there, and down
        ::close(fd);
        return !none || !storage::passText().empty();  // (a pass came from it: it is there, only not now)
    }
    size_t off = 0;
    while (off < req.size()) {
        const ssize_t n = ::send(fd, req.data() + off, req.size() - off, MSG_NOSIGNAL);
        if (n <= 0) break;
        off += size_t(n);
    }
    ::shutdown(fd, SHUT_WR);
    char buf[8192];
    ssize_t n = 0;
    while (said.size() < (8u << 20) && (n = ::read(fd, buf, sizeof buf)) > 0) said.append(buf, size_t(n));
    if (n < 0) said.clear();  // half an answer is none
    ::close(fd);
    return said != "ERR unknown request\n";
}

bool good(const std::string &said) { return said.compare(0, 2, "OK") == 0; }

std::string whyNot(const std::string &said) {
    if (said.compare(0, 11, "ERR locked:") == 0) return "Your encrypted settings are locked: sign in with your password, or run stillwater-storage unlock";
    if (said.compare(0, 11, "ERR not for") == 0) return "Your encrypted settings are open to the installed programs only (after an update: start this again)";
    if (said.compare(0, 4, "ERR ") == 0) return "Encrypted settings: " + said.substr(4, said.find('\n') - 4);
    return "Encrypted settings don't answer";
}

bool fromFile(const std::string &file, std::string &text) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    text.assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

bool toFile(const std::string &file, const std::string &text) {
    ::mkdir(file.substr(0, file.rfind('/')).c_str(), 0755);
    const std::string tmp = file + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        out << text;
        if (!out.flush()) return ::unlink(tmp.c_str()), false;
    }
    return std::rename(tmp.c_str(), file.c_str()) == 0;
}

bool append(const std::string &file, int how, const std::string &line) {
    const int fd = ::open(file.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW | how, 0600);
    if (fd < 0) return false;
    const bool ok = ::write(fd, line.data(), line.size()) == ssize_t(line.size());
    ::close(fd);
    return ok;
}

}  // namespace

bool there() {
    std::string said;
    return ask("SET-LIST", "-", "", said, 3000);
}

Got read(const std::string &name, const std::string &plain, std::string &text, std::string &why, int timeoutMs) {
    text.clear(), why.clear();
    std::string said;
    if (!ask("SET-READ", name, "", said, timeoutMs)) return !plain.empty() && fromFile(plain, text) ? Got::Ok : Got::None;
    if (said.compare(0, 3, "OK\n") == 0) return text = said.substr(3), Got::Ok;
    if (said != "NONE\n") return why = whyNot(said), Got::Shut;
    // The first time: what was in the plain file, or nothing. Written either way, so that no later file counts.
    const bool was = !plain.empty() && fromFile(plain, text);
    ask("SET-WRITE", name, text, said, timeoutMs);
    if (!good(said)) {  // (not by this program: the next one does it) or somebody was quicker
        if (ask("SET-READ", name, "", said, timeoutMs) && said.compare(0, 3, "OK\n") == 0) return text = said.substr(3), Got::Ok;
        return text.clear(), why = whyNot(said), Got::Shut;
    }
    if (was) ::unlink(plain.c_str());
    return was ? Got::Ok : Got::None;
}

bool write(const std::string &name, const std::string &plain, const std::string &text, std::string &why, int timeoutMs) {
    why.clear();
    std::string said;
    if (!ask("SET-WRITE", name, text, said, timeoutMs)) {
        if (!plain.empty() && toFile(plain, text)) return true;
        return why = "Could not write " + plain, false;
    }
    if (good(said)) return plain.empty() || ::unlink(plain.c_str()), true;
    return why = whyNot(said), false;
}

std::vector<std::pair<std::string, size_t>> Shelf::list(std::string &why) const {
    std::vector<std::pair<std::string, size_t>> out;
    why.clear();
    const auto mine = [&](const std::string &n) { return n.size() > tail.size() && n[0] != '.' && n.compare(n.size() - tail.size(), tail.size(), tail) == 0; };
    std::vector<std::pair<std::string, size_t>> files;
    if (DIR *d = ::opendir(plain.c_str())) {
        while (const dirent *e = ::readdir(d)) {
            struct stat st {};
            if (mine(e->d_name) && ::stat((plain + "/" + e->d_name).c_str(), &st) == 0) files.emplace_back(e->d_name, size_t(st.st_size));
        }
        ::closedir(d);
    }
    std::string said;
    if (!ask("SET-LIST", prefix, "", said, 3000)) return files;
    if (!good(said)) return why = whyNot(said), out;
    std::string t, w;
    if (!files.empty() && ask("SET-READ", taken, "", said, 3000) && said == "NONE\n") {
        for (const auto &[n, size] : files)
            if (std::string all; fromFile(plain + "/" + n, all) && ask("SET-WRITE", prefix + n, all, said, 3000) && good(said)) ::unlink((plain + "/" + n).c_str());
        ask("SET-WRITE", taken, "yes\n", said, 3000);
    }
    if (!ask("SET-LIST", prefix, "", said, 3000) || !good(said)) return why = whyNot(said), out;
    said.resize(said.find('\n') == std::string::npos ? said.size() : said.find('\n'));
    for (size_t at = said.find(' '); at != std::string::npos;) {
        const size_t e = said.find(' ', at + 1);
        const std::string one = said.substr(at + 1, e == std::string::npos ? e : e - at - 1);
        const size_t eq = one.rfind('=');
        if (eq != std::string::npos && one.compare(0, prefix.size(), prefix) == 0 && mine(one.substr(prefix.size(), eq - prefix.size())))
            out.emplace_back(one.substr(prefix.size(), eq - prefix.size()), size_t(std::strtoull(one.c_str() + eq + 1, nullptr, 10)));
        at = e;
    }
    return out;
}

Got Shelf::read(const std::string &name, std::string &text) const {
    std::string said;
    if (!ask("SET-READ", prefix + name, "", said, 3000)) return fromFile(plain + "/" + name, text) ? Got::Ok : Got::None;
    if (said.compare(0, 3, "OK\n") != 0) return said == "NONE\n" ? Got::None : Got::Shut;
    return text = said.substr(3), Got::Ok;
}

bool Shelf::begin(const std::string &name, const std::string &line) const {
    std::string said;
    if (ask("SET-WRITE", prefix + name, line, said, 3000)) return good(said);
    ::mkdir(plain.substr(0, plain.rfind('/')).c_str(), 0755), ::mkdir(plain.c_str(), 0700);
    return append(plain + "/" + name, O_CREAT | O_EXCL, line);
}

bool Shelf::add(const std::string &name, const std::string &line) const {
    std::string said;
    return ask("SET-ADD", prefix + name, line, said, 3000) ? good(said) : append(plain + "/" + name, 0, line);
}

bool Shelf::drop(const std::string &name) const {
    std::string said;
    if (ask("SET-DROP", prefix + name, "", said, 3000)) return good(said);
    return ::unlink((plain + "/" + name).c_str()) == 0;
}

std::string exeOf(uint32_t pid, int timeoutMs) {
    const std::string r = storage::request("EXE " + std::to_string(pid) + "\n", nullptr, timeoutMs);
    return r.compare(0, 3, "OK ") == 0 ? r.substr(3) : std::string();
}

}  // namespace stillwater::sealed
