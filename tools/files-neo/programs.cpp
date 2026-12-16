#include "programs.hpp"

#include "spawn.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace files::programs {
namespace {

// No extension (a leading dot is a hidden name, not one), or an installer's .run / .bin
bool runnableName(const std::string &path) {
    std::string name = std::filesystem::path(path).filename().string();
    const size_t start = name.find_first_not_of('.');
    if (start == std::string::npos) return false;
    name = name.substr(start);
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos) return true;
    std::string ext = name.substr(dot + 1);
    for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    return ext == "run" || ext == "bin";
}

// The first bytes of a regular file (O_NONBLOCK: a FIFO named like a program never blocks)
std::string head(const std::string &path, size_t n) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return {};
    std::string buf(n, '\0');
    const ssize_t got = ::read(fd, buf.data(), n);
    ::close(fd);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

std::string dirOf(const std::string &path) {
    std::string d = std::filesystem::path(path).parent_path().string();
    return d.empty() ? "/" : d;
}

}  // namespace

Kind kindOf(const std::string &path) {
    if (!runnableName(path)) return Kind::None;
    const std::string h = head(path, 4);
    if (h.size() >= 4 && h.compare(0, 4, "\x7f" "ELF") == 0) return Kind::Binary;
    if (h.size() >= 2 && h[0] == '#' && h[1] == '!') return Kind::Script;
    return Kind::None;
}

bool isExecutable(const std::string &path) {
    return ::access(path.c_str(), X_OK) == 0;
}

bool makeExecutable(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return false;
    return ::chmod(path.c_str(), st.st_mode | S_IXUSR) == 0;
}

std::string interpreter(const std::string &path) {
    std::string h = head(path, 128);
    if (h.size() < 2 || h[0] != '#' || h[1] != '!') return {};
    h = h.substr(2, h.find('\n') == std::string::npos ? std::string::npos : h.find('\n') - 2);
    const size_t a = h.find_first_not_of(" \t");
    return a == std::string::npos ? std::string() : h.substr(a);
}

bool runInTerminal(const std::string &path) {
    // The path is the script's $0, never part of the shell text
    const std::string hold =
        "\"$0\"; s=$?; printf '\\n[%s ended with status %d. Press Enter to close]' \"${0##*/}\" \"$s\"; read _";
    return openTerminalRunning(dirOf(path), {"/bin/sh", "-c", hold, path});
}

bool run(const std::string &path, Kind kind) {
    if (kind == Kind::Script) return runInTerminal(path);
    return spawnDetached({path}, dirOf(path));
}

}  // namespace files::programs
