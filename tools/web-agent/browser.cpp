// stillwater-web-agent --browser URL: the one program the web agent gets, Google Chrome, in a sandbox. The interface starts it
// once the person has said yes (glue/web_agent_glue.cpp), never the agent itself; this becomes bwrap, which becomes Chrome.
//
// Inside: the system read-only; an /etc of a few files made here (no account names, no hosts of the local network); an empty home
// that is gone with it; no session or system bus, no keyring, no sound, no camera. The display is a socket of its own, made
// with security-context-v1, so to the core it is a sandboxed client: no capture, no clipboard manager's view, no layer
// surfaces, no made-up input. Chrome's own policy, read-only too: no downloads, no file: or browser pages, no addresses of this machine or
// the local network, no sign-in, no saved passwords, no permissions, no extensions, no developer tools.
//
// What it isn't: a wall round the network. It needs the internet, so a Chrome taken over by a page could reach what
// this machine can reach.
#include "browser.hpp"

#include "security-context-v1.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {

constexpr const char *kChromes[] = {"/usr/bin/google-chrome-stable", "/usr/bin/google-chrome", "/opt/google/chrome/google-chrome"};
constexpr const char *kAppId = "dev.stillwater.web-agent";
constexpr const char *kHome = "/home/agent";

// What Chrome may do, as its administrator would say it. `local`: a test's page on this machine is let through.
std::string policy(bool local) {
    std::string block = R"("file://*","chrome://*","chrome-untrusted://*","devtools://*","view-source:*","ftp://*")";
    // (An entry is a host or an address, never a network: the networks are resolverRules()'s.)
    if (!local)
        block += R"(,"localhost","127.0.0.1","0.0.0.0","[::1]","169.254.169.254","*.local","*.internal","*.lan","*.home.arpa")";
    std::string p = "{\"URLBlocklist\":[" + block + "],";
    if (!local) p += R"("LocalNetworkAccessBlockedForUrls":["*"],"InsecurePrivateNetworkRequestsAllowed":false,"HttpsUpgradesEnabled":true,)";
    p += R"("DownloadRestrictions":3,"AllowFileSelectionDialogs":false,"PrintingEnabled":false,)"
         R"("DefaultGeolocationSetting":2,"DefaultNotificationsSetting":2,"DefaultPopupsSetting":2,"DefaultWebUsbGuardSetting":2,"DefaultSerialGuardSetting":2,)"
         R"("DefaultWebHidGuardSetting":2,"DefaultWebBluetoothGuardSetting":2,"DefaultSensorsSetting":2,"DefaultClipboardSetting":2,"DefaultFileSystemReadGuardSetting":2,)"
         R"("DefaultFileSystemWriteGuardSetting":2,"DefaultWindowManagementSetting":2,"DefaultLocalFontsSetting":2,"AudioCaptureAllowed":false,"VideoCaptureAllowed":false,)"
         R"("ScreenCaptureAllowed":false,"PasswordManagerEnabled":false,"AutofillAddressEnabled":false,"AutofillCreditCardEnabled":false,"PaymentMethodQueryEnabled":false,)"
         R"("BrowserSignin":0,"SyncDisabled":true,"DeveloperToolsAvailability":2,"ExtensionInstallBlocklist":["*"],"ExternalProtocolDialogShowAlwaysOpenCheckbox":false,)"
         R"("MetricsReportingEnabled":false,"SafeBrowsingProtectionLevel":1,"SafeBrowsingExtendedReportingEnabled":false,"SearchSuggestEnabled":false,"TranslateEnabled":false,)"
         R"("BackgroundModeEnabled":false,"DefaultBrowserSettingEnabled":false,"PromotionsEnabled":false,"EnableMediaRouter":false,)"
         R"("IncognitoModeAvailability":1,"BrowserGuestModeEnabled":false,"BrowserAddPersonEnabled":false})";
    return p;
}

std::string resolverRules() {
    // Names and addresses that are looked up: a page can't go round the list above by a frame, a picture or a script either.
    std::string r;
    const auto off = [&](const std::string &what) { r += (r.empty() ? "MAP " : ", MAP ") + what + " ~NOTFOUND"; };
    for (const char *n : {"localhost", "*.localhost", "*.local", "*.internal", "*.lan", "*.home.arpa", "127.*", "0.*", "10.*", "192.168.*", "169.254.*"}) off(n);
    for (int i = 16; i < 32; ++i) off("172." + std::to_string(i) + ".*");
    for (const char *n : {"[::1]", "[::]", "[fc*", "[fd*", "[fe80*", "[::ffff:*"}) off(n);
    return r;
}

const char *env(const char *name) {
    const char *v = std::getenv(name);
    return v && *v ? v : nullptr;
}

// Text as a file in memory that bwrap can read by its number.
int dataFd(const std::string &text) {
    const int fd = memfd_create("web-agent", 0);  // kept over the exec
    if (fd < 0 || write(fd, text.data(), text.size()) != ssize_t(text.size()) || lseek(fd, 0, SEEK_SET) != 0) return -1;
    return fd;
}

void onGlobal(void *data, wl_registry *r, uint32_t name, const char *iface, uint32_t) {
    if (!std::strcmp(iface, wp_security_context_manager_v1_interface.name))
        *static_cast<wp_security_context_manager_v1 **>(data) =
            static_cast<wp_security_context_manager_v1 *>(wl_registry_bind(r, name, &wp_security_context_manager_v1_interface, 1));
}
void onGlobalGone(void *, wl_registry *, uint32_t) {}

// Sockets of runs that are over.
void sweep(const std::string &dir) {
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (const dirent *e = readdir(d)) {
        const std::string name = e->d_name;
        if (name.rfind("wayland-", 0) != 0) continue;
        const long pid = std::strtol(name.c_str() + 8, nullptr, 10);
        if (pid > 0 && kill(pid_t(pid), 0) != 0 && errno == ESRCH) unlinkat(dirfd(d), name.c_str(), 0);
    }
    closedir(d);
}

// A display socket whose clients the core knows for sandboxed ones. It works for as long as this process (then bwrap, then
// its children) holds the pipe's other end. "" when the core doesn't do that: then there is no browser.
std::string sandboxedDisplay(const std::string &dir) {
    wl_display *display = wl_display_connect(nullptr);
    if (!display) return {};
    wp_security_context_manager_v1 *manager = nullptr;
    static const wl_registry_listener listener = {onGlobal, onGlobalGone};
    wl_registry_add_listener(wl_display_get_registry(display), &listener, &manager);
    wl_display_roundtrip(display);
    const std::string path = dir + "/wayland-" + std::to_string(getpid());
    sockaddr_un at{};
    at.sun_family = AF_UNIX;
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int alive[2] = {-1, -1};
    if (!manager || fd < 0 || path.size() >= sizeof at.sun_path || pipe(alive) != 0) return {};
    std::memcpy(at.sun_path, path.c_str(), path.size() + 1);
    unlink(path.c_str());
    if (bind(fd, reinterpret_cast<sockaddr *>(&at), sizeof at) != 0 || listen(fd, 16) != 0) return {};
    wp_security_context_v1 *context = wp_security_context_manager_v1_create_listener(manager, fd, alive[0]);
    wp_security_context_v1_set_sandbox_engine(context, "dev.stillwater");
    wp_security_context_v1_set_app_id(context, kAppId);
    wp_security_context_v1_set_instance_id(context, std::to_string(getpid()).c_str());
    wp_security_context_v1_commit(context);
    if (wl_display_roundtrip(display) < 0) return {};
    close(fd);
    close(alive[0]);
    wl_display_disconnect(display);
    return path;  // alive[1] stays open over the exec
}

}  // namespace

bool runsBrowser(std::string &why) {
    if (access("/usr/bin/bwrap", X_OK) != 0) return why = "bubblewrap (bwrap) isn't installed", false;
    for (const char *c : kChromes)
        if (access(c, X_OK) == 0) return true;
    return why = "Google Chrome isn't installed", false;
}

int runBrowser(const std::string &url, bool test) {
    const auto fail = [](const std::string &why) { return std::fprintf(stderr, "stillwater-web-agent: %s\n", why.c_str()), 1; };
    std::string why;
    if (!runsBrowser(why)) return fail(why);
    std::string chrome;
    for (const char *c : kChromes)
        if (chrome.empty() && access(c, X_OK) == 0) chrome = c;
    const char *runtime = env("XDG_RUNTIME_DIR");
    if (!runtime) return fail("no XDG_RUNTIME_DIR");
    const std::string dir = std::string(runtime) + "/stillwater-web-agent";
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return fail("no folder for its socket");
    sweep(dir);
    const std::string display = sandboxedDisplay(dir);
    if (display.empty()) return fail("the compositor gives no sandboxed display");

    const bool local = test && env("STILLWATER_WEB_AGENT_TEST_LOCAL");
    std::vector<std::string> a{"/usr/bin/bwrap", "--die-with-parent", "--new-session", "--unshare-pid", "--unshare-ipc", "--unshare-uts", "--unshare-cgroup-try", "--hostname", "agent", "--clearenv"};
    const auto add = [&](std::initializer_list<std::string> xs) { a.insert(a.end(), xs); };
    const auto file = [&](const std::string &text, const char *to) { add({"--ro-bind-data", std::to_string(dataFd(text)), to}); };
    add({"--ro-bind", "/usr", "/usr", "--ro-bind-try", "/opt", "/opt"});
    for (const char *d : {"/bin", "/sbin", "/lib", "/lib64", "/lib32"}) {
        char to[256];
        const ssize_t n = readlink(d, to, sizeof to - 1);
        if (n > 0) add({"--symlink", std::string(to, size_t(n)), d});
        else add({"--ro-bind-try", d, d});
    }
    add({"--tmpfs", "/etc"});
    for (const char *f : {"/etc/fonts", "/etc/ssl", "/etc/pki", "/etc/ca-certificates", "/etc/crypto-policies", "/etc/resolv.conf", "/etc/nsswitch.conf", "/etc/localtime", "/etc/ld.so.cache",
                          "/etc/ld.so.conf", "/etc/ld.so.conf.d", "/etc/alternatives"})
        add({"--ro-bind-try", f, f});
    const std::string uid = std::to_string(getuid()), gid = std::to_string(getgid());
    file("agent:x:" + uid + ":" + gid + "::" + kHome + ":/bin/false\n", "/etc/passwd");
    file("agent:x:" + gid + ":\n", "/etc/group");
    file("127.0.0.1 localhost agent\n::1 localhost\n", "/etc/hosts");
    for (const char *p : {"/etc/opt/chrome/policies/managed/agent.json", "/etc/opt/chrome_for_testing/policies/managed/agent.json", "/etc/chromium/policies/managed/agent.json"}) file(policy(local), p);
    add({"--proc", "/proc", "--dev", "/dev", "--dev-bind-try", "/dev/dri", "/dev/dri"});
    for (const char *d : {"/dev/nvidia0", "/dev/nvidiactl", "/dev/nvidia-modeset"}) add({"--dev-bind-try", d, d});
    for (const char *d : {"/sys/dev/char", "/sys/devices", "/sys/class/drm", "/sys/bus/pci"}) add({"--ro-bind-try", d, d});
    add({"--tmpfs", "/tmp", "--tmpfs", "/var", "--tmpfs", "/run", "--perms", "0700", "--dir", "/run/agent", "--perms", "0700", "--tmpfs", kHome});
    add({"--bind", display, "/run/agent/wayland-0"});
    for (const auto &[k, v] : std::initializer_list<std::pair<const char *, std::string>>{
             {"HOME", kHome}, {"PATH", "/usr/bin:/bin"}, {"XDG_RUNTIME_DIR", "/run/agent"}, {"WAYLAND_DISPLAY", "wayland-0"}, {"XDG_SESSION_TYPE", "wayland"}, {"LANG", env("LANG") ? env("LANG") : "C.UTF-8"}})
        add({"--setenv", k, v});
    // For test rigs: SRC:DST pairs and arguments of Chrome's, a space between.
    if (const char *binds = test ? env("STILLWATER_WEB_AGENT_TEST_BINDS") : nullptr) {
        std::istringstream in(binds);
        for (std::string b; in >> b;)
            if (const size_t colon = b.find(':'); colon != std::string::npos) add({"--ro-bind", b.substr(0, colon), b.substr(colon + 1)});
    }
    add({"--chdir", kHome, "--", chrome, "--ozone-platform=wayland", "--user-data-dir=" + std::string(kHome) + "/profile", "--no-first-run", "--no-default-browser-check", "--mute-audio",
         "--disable-sync", "--disable-extensions", "--disable-component-update", "--password-store=basic", "--disable-features=DialMediaRouteProvider,WebOTP,WebAuthentication"});
    if (!local) add({"--host-resolver-rules=" + resolverRules()});
    if (const char *more = test ? env("STILLWATER_WEB_AGENT_TEST_ARGS") : nullptr) {
        std::istringstream in(more);
        for (std::string b; in >> b;) a.push_back(b);
    }
    add({"--app=" + url});
    std::vector<char *> argv;
    for (std::string &s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    execv(argv[0], argv.data());
    return fail("bwrap doesn't start");
}
