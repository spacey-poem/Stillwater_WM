#include "pin.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <crypt.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace lockpin {

namespace {

constexpr size_t kMinPin = 4;
constexpr size_t kMaxPin = 8;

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

std::string readHash(const std::string &p, size_t *len) {
    if (len) *len = 0;
    int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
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

bool writeFile(const std::string &p, const std::string &hash, size_t len) {
    const std::string text = hash + '\n' + std::to_string(len) + '\n';
    const std::string tmp = p + ".new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp.c_str(), p.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// PAM_RHOST during a password check, so pam_fprintd stands aside (it skips non-local hosts).
constexpr const char *kPasswordOnlyHost = "stillwater-password-only";

const char *pamService() {
    for (const char *name : {"stillwater-lock", "myshell-lock", "swaylock"}) {
        std::string etc = std::string("/etc/pam.d/") + name, lib = std::string("/usr/lib/pam.d/") + name;
        if (access(etc.c_str(), R_OK) == 0 || access(lib.c_str(), R_OK) == 0) return name;
    }
    return "login";
}

int conversation(int count, const struct pam_message **msg, struct pam_response **resp, void *data) {
    auto *password = static_cast<const std::string *>(data);
    auto *replies = static_cast<struct pam_response *>(calloc(count, sizeof(struct pam_response)));
    if (!replies) return PAM_BUF_ERR;
    for (int i = 0; i < count; ++i) {
        if (msg[i]->msg_style != PAM_PROMPT_ECHO_OFF && msg[i]->msg_style != PAM_PROMPT_ECHO_ON) continue;
        replies[i].resp = strdup(password->c_str());
        if (!replies[i].resp) {
            for (int j = 0; j < i; ++j)
                if (replies[j].resp) {
                    explicit_bzero(replies[j].resp, strlen(replies[j].resp));
                    free(replies[j].resp);
                }
            free(replies);
            return PAM_BUF_ERR;
        }
    }
    *resp = replies;
    return PAM_SUCCESS;
}

}  // namespace

std::string path() {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    std::string dir;
    if (xdg && *xdg) {
        dir = std::string(xdg) + "/stillwater";
    } else {
        const char *home = getenv("HOME");
        if (!home || !*home) return {};
        dir = std::string(home) + "/.config/stillwater";
    }
    mkdir(dir.c_str(), 0755);
    return dir + "/lock-pin";
}

bool valid(const std::string &pin) {
    if (pin.size() < kMinPin || pin.size() > kMaxPin) return false;
    for (char c : pin)
        if (c < '0' || c > '9') return false;
    return true;
}

bool isSet() { return isSetAt(path()); }
bool isSetAt(const std::string &p) {
    return !p.empty() && !readHash(p, nullptr).empty();
}

size_t length() { return lengthAt(path()); }
size_t lengthAt(const std::string &p) {
    size_t len = 0;
    if (!p.empty()) readHash(p, &len);
    return len;
}

bool check(const std::string &pin) { return checkAt(pin, path()); }
bool checkAt(const std::string &pin, const std::string &p) {
    if (p.empty() || !valid(pin)) return false;
    size_t len = 0;
    const std::string hash = readHash(p, &len);
    if (hash.empty()) return false;
    if (!libcrypt().crypt_r) return false;
    struct crypt_data data = {};
    const char *out = libcrypt().crypt_r(pin.c_str(), hash.c_str(), &data);
    bool ok = out && out[0] != '*' && strlen(out) == hash.size() && sameBytes(out, hash.c_str(), hash.size());
    explicit_bzero(&data, sizeof(data));
    if (ok && len == 0) writeFile(p, hash, pin.size());  // an old file learns its length
    return ok;
}

bool store(const std::string &pin) { return storeAt(pin, path()); }
bool storeAt(const std::string &pin, const std::string &p) {
    if (p.empty() || !valid(pin)) return false;
    char setting[CRYPT_GENSALT_OUTPUT_SIZE];
    if (!libcrypt().crypt_r || !libcrypt().gensalt_rn) return false;
    if (!libcrypt().gensalt_rn("$y$", 0, nullptr, 0, setting, sizeof(setting))) return false;
    struct crypt_data data = {};
    const char *out = libcrypt().crypt_r(pin.c_str(), setting, &data);
    std::string hash = out && out[0] != '*' ? out : "";
    explicit_bzero(&data, sizeof(data));
    return !hash.empty() && writeFile(p, hash, pin.size());
}

bool clear() { return clearAt(path()); }
bool clearAt(const std::string &p) {
    return !p.empty() && (unlink(p.c_str()) == 0 || errno == ENOENT);
}

bool checkOwnPassword(const std::string &password) {
    struct passwd *pw = getpwuid(getuid());
    if (!pw || !pw->pw_name || password.empty()) return false;
    const struct pam_conv conv = {conversation, const_cast<std::string *>(&password)};
    pam_handle_t *handle = nullptr;
    int rc = pam_start(pamService(), pw->pw_name, &conv, &handle);
    if (rc != PAM_SUCCESS) return false;
    // A typed password only: pam_fprintd (in common-auth once fingerprint is on) would otherwise
    // wait for a finger first, and fight the lock's own fprintd verify. It skips requests with a
    // remote host, so name one for the check alone.
    pam_set_item(handle, PAM_RHOST, kPasswordOnlyHost);
    rc = pam_authenticate(handle, 0);
    pam_set_item(handle, PAM_RHOST, nullptr);
    if (rc == PAM_SUCCESS) pam_setcred(handle, PAM_REFRESH_CRED);
    pam_end(handle, rc);
    return rc == PAM_SUCCESS;
}

}  // namespace lockpin
