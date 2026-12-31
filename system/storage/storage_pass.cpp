// stillwater-storage-pass: starts one of the programs that may ask for app storage, with a pass
// that proves it to stillwater-storaged (docs/storage.md "Who can reach a space").
//
//   stillwater-storage-pass app|files|interface|settings|agent [arguments...]
//
// Installed root:stillwater-storage, mode 2755 (stillwater-system-setup activate storage). Nobody is
// in that group, so a connection that carries it can only come from this program: that is how the
// daemon knows who asks. stillwater-app and stillwater-files-neo run it first thing (becomeTrusted in
// libs/plugins/plugins/storage_client.cpp); so does stillwater-interface (plugin/split/process.cpp), which gets plugins'
// keys for saved values only, Settings and stillwater-web-agent, for sealed settings; anyone else may too, and gets the same genuine program:
//
//   1. It asks the daemon for a pass, good for this process (pid and start time) and role only.
//   2. It gives the group up for good.
//   3. It drops every environment variable that makes a library load someone's code.
//   4. It becomes the installed program, by its fixed path, the pass on an inherited descriptor
//      (STILLWATER_STORAGE_PASS_FD; -1: none, the program runs without storage).
//
// The program's file can't be read by others (mode 711), so from that exec on the kernel lets no
// other program of the person look into the process (ptrace, /proc/<pid>/fd). Where the file can be
// read, no pass is asked for.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

extern char **environ;

namespace {

std::string ask(const std::string &role) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return {};
    // It answers one request at a time: an image being made takes a few seconds. The desktop doesn't wait for that.
    timeval tv{role == "interface" ? 1 : 10, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strcpy(a.sun_path, STILLWATER_STORAGED_SOCKET_PATH);
    std::string reply;
    const std::string req = "PASS " + role + "\n";
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
        ::send(fd, req.data(), req.size(), MSG_NOSIGNAL) == ssize_t(req.size()) && ::shutdown(fd, SHUT_WR) == 0) {
        char buf[512];
        for (ssize_t n; reply.size() < 1024 && (n = ::read(fd, buf, sizeof buf)) > 0;) reply.append(buf, size_t(n));
    }
    ::close(fd);
    if (reply.rfind("OK ", 0) != 0) return {};
    reply = reply.substr(3, reply.find('\n') - 3);
    return reply;
}

// Variables that name code to load, or files that name it, for the libraries these programs use:
// the dynamic loader's, the graphics, sound and crypto libraries' driver and module folders; and our
// own for tests. Toolkits' (GTK, Qt) stay: they matter to the apps Files starts, not to it.
bool loadsCode(const std::string &name, const char *value, bool agent) {
    // The agent sends a server's key: not past somebody's own certificates, nor with a log to read it by.
    if (agent)
        for (const char *p : {"SSL_CERT_", "SSLKEYLOGFILE", "CURL_", "STILLWATER_NET_", "STILLWATER_WEB_AGENT_TEST"})
            if (name.compare(0, std::strlen(p), p) == 0) return true;
    for (const char *p : {"LD_", "GLIBC_TUNABLES", "GCONV_PATH", "LOCPATH", "STILLWATER_STORAGE", "STILLWATER_APP_DUMPABLE", "STILLWATER_WASM_LIB",
                          "STILLWATER_SYSTEM_PLUGINS", "STILLWATER_SETTINGS_PLUGINS", "LIBGL_DRIVERS_", "EGL_DRIVERS_", "GBM_BACKENDS_",
                          "__EGL_VENDOR_", "__EGL_EXTERNAL_", "LIBVA_DRIVERS_", "VDPAU_DRIVER_PATH", "PIPEWIRE_MODULE_DIR", "PIPEWIRE_CONFIG_",
                          "SPA_", "ALSA_", "PULSE_CONFIG", "PULSE_CLIENTCONFIG", "PULSE_DLPATH", "LADSPA_", "OPENSSL_", "PKCS11_", "P11_KIT_",
                          "GIO_EXTRA_MODULES", "GIO_MODULE_DIR"})
        if (name.compare(0, std::strlen(p), p) == 0) return true;
    // A driver's name turns into a file's: with a slash in it, anyone's file.
    for (const char *n : {"LIBVA_DRIVER_NAME", "MESA_LOADER_DRIVER_OVERRIDE", "GALLIUM_DRIVER", "GBM_BACKEND", "VDPAU_DRIVER"})
        if (name == n && std::strchr(value, '/')) return true;
    return false;
}

void cleanEnvironment(bool agent) {
    std::vector<char *> keep;
    for (char **e = environ; e && *e; ++e) {
        const char *eq = std::strchr(*e, '=');
        if (eq && !loadsCode(std::string(*e, size_t(eq - *e)), eq + 1, agent)) keep.push_back(*e);
    }
    ::clearenv();
    for (char *kv : keep) ::putenv(kv);
}

}  // namespace

int main(int argc, char **argv) {
    const std::string role = argc > 1 ? argv[1] : "";
    const char *program = role == "app" ? STILLWATER_BINDIR "/stillwater-app" : role == "files" ? STILLWATER_BINDIR "/stillwater-files-neo"
                          : role == "interface" ? STILLWATER_BINDIR "/stillwater-interface" : role == "settings" ? STILLWATER_BINDIR "/stillwater-settings"
                          : role == "agent" ? STILLWATER_BINDIR "/stillwater-web-agent" : nullptr;
    if (!program) {
        std::fputs("usage: stillwater-storage-pass app|files|interface|settings|agent [arguments...]\n", stderr);
        return 2;
    }
    for (int fd; (fd = ::open("/dev/null", O_RDWR)) >= 0;)  // 0-2 open: nothing of ours lands there
        if (fd > 2) {
            ::close(fd);
            break;
        }
    const uid_t ruid = ::getuid();
    const gid_t rgid = ::getgid();
    std::string pass;
    if (::getegid() != rgid) {
        // access() asks as the person: whoever can read the program could look into it running.
        if (::access(program, R_OK) == 0 && ruid != 0)
            std::fprintf(stderr, "stillwater-storage-pass: %s can be read (mode 711 expected): no app storage\n", program);
        else
            pass = ask(role);
    }
    if (::setresgid(rgid, rgid, rgid) != 0 || ::getegid() != rgid) return 126;
    cleanEnvironment(role == "agent");
    int fd = -1;
    if (!pass.empty()) {
        fd = ::memfd_create("storage-pass", 0);  // inherited: the program closes it once read
        if (fd >= 0 && (::write(fd, pass.data(), pass.size()) != ssize_t(pass.size()) || ::lseek(fd, 0, SEEK_SET) != 0)) ::close(fd), fd = -1;
    }
    ::setenv("STILLWATER_STORAGE_PASS_FD", std::to_string(fd).c_str(), 1);
    std::vector<char *> args{const_cast<char *>(program)};
    for (int i = 2; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);
    ::execv(program, args.data());
    std::fprintf(stderr, "stillwater-storage-pass: %s: %s\n", program, std::strerror(errno));
    return 127;
}
