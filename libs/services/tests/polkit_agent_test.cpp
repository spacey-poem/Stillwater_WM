// The polkit agent against a stand-in polkitd on a private bus (run inside dbus-run-session)
// and a stand-in helper script: registration, a wrong then a right password, cancel, and a
// request polkitd withdraws.
#include "services/polkit_agent.hpp"

#include <systemd/sd-bus.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

using namespace stillwater::svc;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static std::string sender;
static int reg(sd_bus_message *m, void *, sd_bus_error *) {
    sender = sd_bus_message_get_sender(m);
    return sd_bus_reply_method_return(m, "");
}
static const sd_bus_vtable vt[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterAuthenticationAgent", "(sa{sv})ss", "", reg, 0),
    SD_BUS_METHOD("UnregisterAuthenticationAgent", "(sa{sv})s", "", reg, 0),
    SD_BUS_VTABLE_END};

// BeginAuthentication as polkitd makes it; the reply's error name ("" for an empty reply).
static std::string begin(sd_bus *bus, const char *cookie) {
    sd_bus_message *m = nullptr;
    sd_bus_message_new_method_call(bus, &m, sender.c_str(), "/org/myshell/PolicyKit1/AuthenticationAgent",
                                   "org.freedesktop.PolicyKit1.AuthenticationAgent", "BeginAuthentication");
    sd_bus_message_append(m, "sss", "org.example.act", "Do the thing", "icon");
    sd_bus_message_open_container(m, 'a', "{ss}");
    sd_bus_message_append(m, "{ss}", "program", "/usr/bin/thing");
    sd_bus_message_close_container(m);
    sd_bus_message_append(m, "s", cookie);
    sd_bus_message_open_container(m, 'a', "(sa{sv})");
    sd_bus_message_open_container(m, 'r', "sa{sv}");
    sd_bus_message_append(m, "s", "unix-user");
    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_append(m, "{sv}", "uid", "u", unsigned(getuid()));
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    const int r = sd_bus_call(bus, m, 10 * 1000000, &err, nullptr);
    std::string name = r < 0 && err.name ? err.name : "";
    sd_bus_error_free(&err);
    sd_bus_message_unref(m);
    return name;
}

static bool waitFor(PolkitAgent &a, PolkitView &v, bool (*pred)(const PolkitView &)) {
    for (int i = 0; i < 100; ++i) {
        a.take(v);
        if (pred(v)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

int main() {
    char dir[] = "/tmp/polkit_test_XXXXXX";
    if (!mkdtemp(dir)) return 2;
    const std::string helper = std::string(dir) + "/helper";
    {
        // f1..f3: pam_fprintd first (a miss then the password; a match; misses only, then PAM gives up).
        std::ofstream(helper) << "#!/bin/bash\nread cookie\n"
                                 "case $cookie in\n"
                                 "f1) echo 'PAM_TEXT_INFO Place your finger on the reader'; sleep 0.3; echo 'PAM_ERROR_MSG Failed to match fingerprint';"
                                 " echo 'PAM_TEXT_INFO Place your finger on the reader'; sleep 0.3;;\n"
                                 "f2) echo 'PAM_TEXT_INFO Place your finger on the reader'; sleep 0.3; echo SUCCESS; exit 0;;\n"
                                 "f3) echo 'PAM_TEXT_INFO Place your finger on the reader'; sleep 0.3; echo 'PAM_ERROR_MSG Failed to match fingerprint'; echo FAILURE; exit 1;;\n"
                                 "esac\n"
                                 "[ \"$cookie\" = c1 -o \"$cookie\" = c2 -o \"$cookie\" = c3 -o \"$cookie\" = f1 ] || exit 1\n"
                                 "echo 'PAM_PROMPT_ECHO_OFF Password: '\nread pw\n"
                                 "if [ \"$pw\" = secret ]; then echo SUCCESS; exit 0; fi\necho 'PAM_ERROR_MSG Sorry'\necho FAILURE\nexit 1\n";
    }
    chmod(helper.c_str(), 0755);
    setenv("MYSHELL_POLKIT_HELPER", helper.c_str(), 1);
    setenv("XDG_SESSION_ID", "42", 1);
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!addr) return std::printf("run inside dbus-run-session\n"), 2;
    setenv("DBUS_SYSTEM_BUS_ADDRESS", addr, 1);

    sd_bus *bus = nullptr;
    sd_bus_slot *slot = nullptr;
    sd_bus_open_user(&bus);
    sd_bus_add_object_vtable(bus, &slot, "/org/freedesktop/PolicyKit1/Authority", "org.freedesktop.PolicyKit1.Authority", vt, nullptr);
    sd_bus_request_name(bus, "org.freedesktop.PolicyKit1", 0);
    std::thread serve([&] { for (int i = 0; i < 800; ++i) { while (sd_bus_process(bus, nullptr) > 0) {} sd_bus_wait(bus, 50000); } });

    PolkitAgent a;
    CHECK(a.start());
    for (int i = 0; i < 100 && sender.empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(!sender.empty() && a.registered());

    sd_bus *caller = nullptr;
    sd_bus_open_user(&caller);
    PolkitView v;
    std::string result = "pending";
    std::thread t1([&] { result = begin(caller, "c1"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && !x.busy && x.prompt == "Password:"; }));
    CHECK(v.actionId == "org.example.act" && v.message == "Do the thing" && v.details.size() == 1 && v.identities.size() == 1);
    a.submit("wrong");
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.failures == 1 && !x.busy && !x.prompt.empty(); }));
    CHECK(v.errorText == "Sorry");
    a.submit("secret");
    t1.join();
    CHECK(result.empty());
    CHECK(waitFor(a, v, [](const PolkitView &x) { return !x.active; }));

    std::thread t2([&] { result = begin(caller, "c2"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && !x.busy; }));
    a.cancel();
    t2.join();
    CHECK(result == "org.freedesktop.PolicyKit1.Error.Cancelled");

    // A fingerprint, then the password: waiting (the reader's instruction, no prompt), a miss counted,
    // then the prompt with the miss as a note rather than an error.
    std::thread t3([&] { result = begin(caller, "f1"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && x.waiting(); }));
    CHECK(v.infoText == "Place your finger on the reader" && v.prompt.empty());
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.scanMisses == 1; }));
    CHECK(waitFor(a, v, [](const PolkitView &x) { return !x.busy && x.prompt == "Password:"; }));
    CHECK(!v.waiting() && v.errorText.empty() && v.infoText == "Failed to match fingerprint");
    a.submit("secret");
    t3.join();
    CHECK(result.empty());
    CHECK(waitFor(a, v, [](const PolkitView &x) { return !x.active; }));

    // A match: success with no prompt at all.
    std::thread t4([&] { result = "pending"; result = begin(caller, "f2"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && x.waiting(); }));
    t4.join();
    CHECK(result.empty());

    // Misses until PAM gives up: a new conversation (the reader again), not "Authentication failed".
    std::thread t5([&] { result = begin(caller, "f3"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && x.failures == 1 && x.waiting(); }));
    a.cancel();
    t5.join();
    CHECK(result == "org.freedesktop.PolicyKit1.Error.Cancelled");

    // Held (a lock, another's desk on screen): the one on screen goes, a new one doesn't come up, a withdrawn one is
    // answered; then the first is asked again, from the start, and the next after it.
    std::string r6 = "pending", r7 = "pending";
    sd_bus *caller2 = nullptr;
    sd_bus_open_user(&caller2);
    std::thread t6([&] { r6 = begin(caller, "c1"); });
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && !x.busy; }));
    a.hold(true);
    CHECK(waitFor(a, v, [](const PolkitView &x) { return !x.active; }));
    std::thread t7([&] { r7 = begin(caller2, "c3"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    a.take(v);
    CHECK(!v.active && r6 == "pending" && r7 == "pending");
    a.hold(false);
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && !x.busy && x.prompt == "Password:"; }));
    a.submit("secret");
    t6.join();
    CHECK(r6.empty() && r7 == "pending");
    CHECK(waitFor(a, v, [](const PolkitView &x) { return x.active && !x.busy; }));
    a.cancel();
    t7.join();
    CHECK(r7 == "org.freedesktop.PolicyKit1.Error.Cancelled");

    a.stop();
    std::printf(fails ? "FAILED\n" : "ok\n");
    serve.detach();
    return fails;
}
