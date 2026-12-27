#include "pin.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace lockpin {

namespace {

// One "PIN <user> <what>" to myshell-userswitchd: its answer, "" when there's none.
std::string ask(const std::string &user, const std::string &what, int timeoutMs) {
    if (user.empty() || user.find_first_of(" \n") != std::string::npos || what.find('\n') != std::string::npos) return {};
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return {};
    const timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const char *path = getenv("MYSHELL_USER_SWITCH_SOCKET");
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path && *path ? path : "/run/myshell/user-switch.sock");
    std::string out;
    if (connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
        std::string req;
        req.reserve(user.size() + what.size() + 8);
        req.append("PIN ").append(user).append(" ").append(what).append("\n");
        const bool sent = send(s, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size());
        explicit_bzero(req.data(), req.size());
        char buf[128];
        ssize_t n;
        do n = sent ? recv(s, buf, sizeof(buf), 0) : 0;
        while (n < 0 && errno == EINTR);
        if (n > 0) out.assign(buf, static_cast<size_t>(n));
        out.resize(std::min(out.size(), out.find('\n')));
    }
    close(s);
    return out;
}

// PAM_RHOST during a password check, so pam_fprintd stands aside (it skips non-local hosts). Only
// for the services after the first in pamService(): pam_visage doesn't look at it, so with those a
// face in view passes any text.
constexpr const char *kPasswordOnlyHost = "stillwater-password-only";

const char *pamService() {
    // stillwater-password (system/userswitch): the typed password and nothing else.
    for (const char *name : {"stillwater-password", "stillwater-lock", "myshell-lock", "swaylock"}) {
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

std::string ownName() {
    const struct passwd *pw = getpwuid(getuid());
    return pw && pw->pw_name ? pw->pw_name : "";
}

State state(const std::string &user) {
    State st;
    const std::string r = ask(user, "?", 400);
    unsigned len = 0;
    int left = 0;
    if (sscanf(r.c_str(), "OK %u %d", &len, &left) == 2) st = {true, len, left};
    return st;
}

Answer check(const std::string &user, const std::string &pin) {
    std::string what = "CHECK " + pin;
    const std::string r = ask(user, what, 10000);
    explicit_bzero(what.data(), what.size());
    return r == "OK" ? Answer::Right : r == "ERR auth" ? Answer::Wrong : Answer::PasswordFirst;
}

void passwordWas(const std::string &user, const std::string &password) {
    std::string what = "ALLOW " + password;
    ask(user, what, 5000);
    explicit_bzero(what.data(), what.size());
}

bool checkOwnPassword(const std::string &password) {
    struct passwd *pw = getpwuid(getuid());
    if (!pw || !pw->pw_name || password.empty()) return false;
    const struct pam_conv conv = {conversation, const_cast<std::string *>(&password)};
    pam_handle_t *handle = nullptr;
    int rc = pam_start(pamService(), pw->pw_name, &conv, &handle);
    if (rc != PAM_SUCCESS) return false;
    // Without stillwater-password: pam_fprintd (in common-auth once fingerprint is on) would wait for
    // a finger first, and fight the lock's own fprintd verify. It skips requests with a remote host.
    pam_set_item(handle, PAM_RHOST, kPasswordOnlyHost);
    rc = pam_authenticate(handle, 0);
    pam_set_item(handle, PAM_RHOST, nullptr);
    if (rc == PAM_SUCCESS) pam_setcred(handle, PAM_REFRESH_CRED);
    pam_end(handle, rc);
    return rc == PAM_SUCCESS;
}

}  // namespace lockpin
