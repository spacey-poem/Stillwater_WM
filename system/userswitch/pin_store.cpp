#include "pin_store.hpp"

#include <cerrno>
#include <crypt.h>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pinstore {

namespace {

// Not in /var/lib/stillwater: that one belongs to the machine's first account.
constexpr const char *kDir = "/var/lib/stillwater-pins";
constexpr size_t kMinPin = 4;
constexpr size_t kMaxPin = 8;

std::string pathOf(uid_t uid) { return std::string(kDir) + "/" + std::to_string(uid); }

// libxcrypt, opened at run time: Fedora and Arch ship libcrypt.so.2, Debian and Ubuntu the same
// library as libcrypt.so.1, and a binary linked to one doesn't start on the other. Only the types
// come from <crypt.h>. nullptr members when neither is there (no PIN then; the password still works).
struct Crypt {
    char *(*crypt_r)(const char *, const char *, struct crypt_data *) = nullptr;
    char *(*gensalt_rn)(const char *, unsigned long, const char *, int, char *, int) = nullptr;
};
const Crypt &libcrypt() {
    static const Crypt c = [] {
        Crypt r;
        void *h = dlopen("libcrypt.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!h) h = dlopen("libcrypt.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return r;
        r.crypt_r = reinterpret_cast<decltype(r.crypt_r)>(dlsym(h, "crypt_r"));
        r.gensalt_rn = reinterpret_cast<decltype(r.gensalt_rn)>(dlsym(h, "crypt_gensalt_rn"));
        return r;
    }();
    return c;
}

bool sameBytes(const char *a, const char *b, size_t n) {
    unsigned char d = 0;
    for (size_t i = 0; i < n; ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

std::string readHash(uid_t uid, size_t *len) {
    if (len) *len = 0;
    int fd = open(pathOf(uid).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return {};
    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return {};
    std::string text(buf, static_cast<size_t>(n));
    size_t eol = text.find('\n');
    std::string hash = text.substr(0, eol);
    while (!hash.empty() && hash.back() == '\r') hash.pop_back();
    if (hash.rfind("$y$", 0) != 0) return {};  // only ever one we wrote
    if (len && eol != std::string::npos) {
        size_t l = strtoul(text.c_str() + eol + 1, nullptr, 10);
        if (l >= kMinPin && l <= kMaxPin) *len = l;
    }
    return hash;
}

bool writeFile(uid_t uid, const std::string &hash, size_t len) {
    if (mkdir(kDir, 0700) != 0 && errno != EEXIST) return false;
    const std::string p = pathOf(uid);
    const std::string text = hash + '\n' + std::to_string(len) + '\n';
    const std::string tmp = p + ".new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp.c_str(), p.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

}  // namespace

bool valid(const std::string &pin) {
    return pin.size() >= kMinPin && pin.size() <= kMaxPin && pin.find_first_not_of("0123456789") == std::string::npos;
}

size_t length(uid_t uid) {
    size_t len = 0;
    return readHash(uid, &len).empty() ? 0 : len;
}

bool check(uid_t uid, const std::string &pin) {
    if (!valid(pin) || !libcrypt().crypt_r) return false;
    const std::string hash = readHash(uid, nullptr);
    if (hash.empty()) return false;
    struct crypt_data data = {};
    const char *out = libcrypt().crypt_r(pin.c_str(), hash.c_str(), &data);
    const bool ok = out && out[0] != '*' && strlen(out) == hash.size() && sameBytes(out, hash.c_str(), hash.size());
    explicit_bzero(&data, sizeof(data));
    return ok;
}

bool store(uid_t uid, const std::string &pin) {
    if (!valid(pin) || !libcrypt().crypt_r || !libcrypt().gensalt_rn) return false;
    char setting[CRYPT_GENSALT_OUTPUT_SIZE];
    if (!libcrypt().gensalt_rn("$y$", 0, nullptr, 0, setting, sizeof(setting))) return false;
    struct crypt_data data = {};
    const char *out = libcrypt().crypt_r(pin.c_str(), setting, &data);
    const std::string hash = out && out[0] != '*' ? out : "";
    explicit_bzero(&data, sizeof(data));
    return !hash.empty() && writeFile(uid, hash, pin.size());
}

bool clear(uid_t uid) { return unlink(pathOf(uid).c_str()) == 0 || errno == ENOENT; }

}  // namespace pinstore
