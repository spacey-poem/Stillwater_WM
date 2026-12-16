// pam_stillwater_storage.so: opens a person's app storage when they sign in with their password
// (docs/storage.md). It never refuses anything: every entry returns PAM_IGNORE or PAM_SUCCESS, and
// a storage daemon that is missing, slow or failing costs the sign-in nothing but a log line.
//
//   auth     keeps the password the stack collected (pam_unix's PAM_AUTHTOK), until the session
//   session  open: SESSION-OPEN <uid> + the password to stillwater-storaged (only reached after the
//            authentication succeeded); close: SESSION-CLOSE <uid> (the last one locks)
//   password the password changed (passwd): REKEY <uid> with the old and new ones
//
// /etc/pam.d/gdm-password (and myshell-switch), after the auth and session lines:
//   -auth     optional pam_stillwater_storage.so
//   -session  optional pam_stillwater_storage.so
// and in the password stack (passwd, or system-auth's password lines), after pam_unix:
//   -password optional pam_stillwater_storage.so
#define PAM_SM_AUTH
#define PAM_SM_SESSION
#define PAM_SM_PASSWORD
#include <security/pam_ext.h>
#include <security/pam_modules.h>

#include <cerrno>
#include <cstring>
#include <string.h>  // explicit_bzero
#include <poll.h>
#include <pwd.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <syslog.h>
#include <unistd.h>

#include <openssl/crypto.h>

namespace {

constexpr const char *kSocket = "/run/stillwater-storaged.sock";
constexpr const char *kData = "stillwater-storage-pw";

void cleanse(std::string &s) {
    if (!s.empty()) ::explicit_bzero(s.data(), s.size());
    s.clear();
}

void freePassword(pam_handle_t *, void *data, int) {
    auto *s = static_cast<std::string *>(data);
    cleanse(*s);
    delete s;
}

bool uidOf(pam_handle_t *h, uid_t &uid) {
    const char *user = nullptr;
    if (pam_get_user(h, &user, nullptr) != PAM_SUCCESS || !user) return false;
    const struct passwd *pw = ::getpwnam(user);
    if (!pw) return false;
    uid = pw->pw_uid;
    return true;
}

// One request, one reply line; "" when the daemon isn't there (or took too long: 15 s).
std::string ask(std::string &req) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return {};
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strcpy(a.sun_path, kSocket);
    std::string reply;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) {
        size_t off = 0;
        while (off < req.size()) {
            const ssize_t n = ::send(fd, req.data() + off, req.size() - off, MSG_NOSIGNAL);
            if (n <= 0) break;
            off += size_t(n);
        }
        ::shutdown(fd, SHUT_WR);
        pollfd pf{fd, POLLIN, 0};
        char buf[512];
        while (::poll(&pf, 1, 15000) > 0) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n <= 0) break;
            reply.append(buf, size_t(n));
            if (reply.find('\n') != std::string::npos) break;
        }
    }
    ::close(fd);
    cleanse(req);
    if (const size_t e = reply.find('\n'); e != std::string::npos) reply.resize(e);
    return reply;
}

}  // namespace

#define SW_EXPORT __attribute__((visibility("default")))
extern "C" {

SW_EXPORT PAM_EXTERN int pam_sm_authenticate(pam_handle_t *h, int, int, const char **) {
    const void *tok = nullptr;
    if (pam_get_item(h, PAM_AUTHTOK, &tok) == PAM_SUCCESS && tok && *static_cast<const char *>(tok))
        pam_set_data(h, kData, new std::string(static_cast<const char *>(tok)), freePassword);
    return PAM_IGNORE;
}

SW_EXPORT PAM_EXTERN int pam_sm_setcred(pam_handle_t *, int, int, const char **) { return PAM_IGNORE; }

SW_EXPORT PAM_EXTERN int pam_sm_open_session(pam_handle_t *h, int, int, const char **) {
    uid_t uid;
    if (!uidOf(h, uid)) return PAM_IGNORE;
    const void *data = nullptr;
    std::string req = "SESSION-OPEN " + std::to_string(uid) + "\n";
    if (pam_get_data(h, kData, &data) == PAM_SUCCESS && data) req += *static_cast<const std::string *>(data);
    pam_set_data(h, kData, nullptr, nullptr);  // the password is wiped now (its cleanup runs)
    const std::string reply = ask(req);
    if (reply.empty()) pam_syslog(h, LOG_INFO, "stillwater-storaged isn't running: app storage stays locked");
    else if (reply.rfind("OK", 0) != 0) pam_syslog(h, LOG_WARNING, "app storage: %s", reply.c_str());
    return PAM_SUCCESS;
}

SW_EXPORT PAM_EXTERN int pam_sm_close_session(pam_handle_t *h, int, int, const char **) {
    uid_t uid;
    if (!uidOf(h, uid)) return PAM_IGNORE;
    std::string req = "SESSION-CLOSE " + std::to_string(uid) + "\n";
    ask(req);
    return PAM_SUCCESS;
}

SW_EXPORT PAM_EXTERN int pam_sm_chauthtok(pam_handle_t *h, int flags, int, const char **) {
    if (!(flags & PAM_UPDATE_AUTHTOK)) return PAM_IGNORE;  // the first pass only checks
    uid_t uid;
    const void *oldTok = nullptr, *newTok = nullptr;
    if (!uidOf(h, uid) || pam_get_item(h, PAM_OLDAUTHTOK, &oldTok) != PAM_SUCCESS || !oldTok ||
        pam_get_item(h, PAM_AUTHTOK, &newTok) != PAM_SUCCESS || !newTok)
        return PAM_IGNORE;
    std::string req = "REKEY " + std::to_string(uid) + "\n" + static_cast<const char *>(oldTok) + "\n" +
                      static_cast<const char *>(newTok);
    const std::string reply = ask(req);
    if (!reply.empty() && reply.rfind("OK", 0) != 0) pam_syslog(h, LOG_WARNING, "app storage key: %s", reply.c_str());
    return PAM_IGNORE;
}

}  // extern "C"
