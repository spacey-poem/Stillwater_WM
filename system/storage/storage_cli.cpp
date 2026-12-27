// stillwater-storage: the apps' encrypted storage from a terminal (docs/storage.md).
//   stillwater-storage status                    unset | locked | unlocked, and how many images are open
//   stillwater-storage unlock                    asks your password (after a sign-in without one)
//   stillwater-storage lock                      closes every image, forgets the key until you unlock
//   stillwater-storage rekey                     old then new password (when passwd's PAM stack doesn't)
//   sudo stillwater-storage forget-publisher <app>   another publisher's app of that id may have the space
//   sudo stillwater-storage reset-class <app>        wipes the app's image and clears its class pin
// Tests (system/storage/test.sh), with STILLWATER_STORAGED_SOCKET:
//   stillwater-storage list
//   stillwater-storage open <app> [write <name> <text> | read <name> | owner]
//   stillwater-storage session-open <uid> | session-close <uid>   (root; the password on stdin)
// Passwords come from stdin, one per line (the terminal's echo off when it is one).
#include "plugins/storage_client.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace sto = stillwater::storage;

namespace {

std::string readSecret(const char *prompt) {
    const bool tty = ::isatty(0);
    termios old{};
    if (tty) {
        std::fprintf(stderr, "%s", prompt);
        ::tcgetattr(0, &old);
        termios quiet = old;
        quiet.c_lflag &= ~tcflag_t(ECHO);
        ::tcsetattr(0, TCSANOW, &quiet);
    }
    std::string s;
    std::getline(std::cin, s);
    if (tty) {
        ::tcsetattr(0, TCSANOW, &old);
        std::fputc('\n', stderr);
    }
    return s;
}

int answer(const std::string &reply) {
    if (reply.empty()) {
        std::cerr << "stillwater-storaged isn't running (system/storage/install.sh)\n";
        return 1;
    }
    std::cout << reply << '\n';
    return reply.rfind("OK", 0) == 0 ? 0 : 1;
}

int usage() {
    std::cerr << "usage: stillwater-storage status|unlock|lock|rekey\n"
                 "       sudo stillwater-storage forget-publisher <app>\n"
                 "       sudo stillwater-storage reset-class <app>\n"
                 "       stillwater-storage open <app> [write <name> <text> | read <name> | owner]\n"
                 "       stillwater-storage session-open <uid> | session-close <uid>\n";
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) return usage();
    const std::string verb = argv[1];
    if (verb == "status" || verb == "lock" || verb == "list") {
        std::string v = verb;
        for (char &c : v) c = char(std::toupper(c));
        return answer(sto::request(v + "\n"));
    }
    if (verb == "unlock") {
        std::string req = "UNLOCK\n" + readSecret("Password: ");
        return answer(sto::request(req));
    }
    if (verb == "rekey") {
        const std::string o = readSecret("Old password: "), n = readSecret("New password: ");
        return answer(sto::request("REKEY\n" + o + "\n" + n));
    }
    if ((verb == "session-open" || verb == "session-close") && argc == 3) {
        std::string req = (verb == "session-open" ? "SESSION-OPEN " : "SESSION-CLOSE ") + std::string(argv[2]) + "\n";
        if (verb == "session-open") req += readSecret("Password: ");
        return answer(sto::request(req));
    }
    if ((verb == "forget-publisher" || verb == "reset-class") && argc == 3) {
        const char *who = std::getenv("SUDO_UID");
        const std::string cmd = verb == "reset-class" ? "RESET-CLASS " : "FORGET-PUBLISHER ";
        return answer(sto::request(cmd + std::string(who ? who : "0") + " " + argv[2] + "\n"));
    }
    if (verb == "open" && argc >= 3) {
        std::string why;
        const int dir = sto::openApp(argv[2], why);
        if (dir < 0) {
            std::cout << "ERR " << why << '\n';
            return 1;
        }
        int rc = 0;
        if (argc == 6 && !std::strcmp(argv[3], "write")) {
            const int fd = ::openat(dir, argv[4], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
            const size_t n = std::strlen(argv[5]);
            rc = (fd >= 0 && ::write(fd, argv[5], n) == ssize_t(n) && ::fsync(fd) == 0) ? 0 : 1;
            if (fd >= 0) ::close(fd);
            std::cout << (rc ? "ERR write\n" : "OK\n");
        } else if (argc == 5 && !std::strcmp(argv[3], "read")) {
            const int fd = ::openat(dir, argv[4], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            char buf[4096];
            const ssize_t n = fd >= 0 ? ::read(fd, buf, sizeof buf) : -1;
            if (fd >= 0) ::close(fd);
            rc = n < 0;
            if (n >= 0) std::cout << "OK " << std::string(buf, size_t(n)) << '\n';
            else std::cout << "ERR read\n";
        } else if (argc == 4 && !std::strcmp(argv[3], "owner")) {
            struct stat st;
            rc = ::fstat(dir, &st) != 0;
            std::cout << "OK " << st.st_uid << " " << std::oct << (st.st_mode & 07777) << std::dec << '\n';
        } else {
            std::cout << "OK /proc/self/fd/" << dir << '\n';
        }
        ::close(dir);
        return rc;
    }
    return usage();
}
