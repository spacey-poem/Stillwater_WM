// The session's polkit authentication agent, served by the plugin itself (sd-bus),
// in place of the shell's PolkitAgent (MyShell repo system/polkitagent.cpp, PolkitQt1).
// polkitd calls BeginAuthentication on it when something needs a password (pkexec, disk
// mounts, system settings); the UI (shell_ui/prompts/polkit_ui.hpp) asks for it, and the answer goes to
// polkit-agent-helper-1, the setuid helper every agent uses: it talks PAM and, on
// success, tells polkitd itself.
//
//   polkitd --BeginAuthentication--> thread --spawns--> helper <-- stdin: cookie, answers
//                                               helper --> stdout: PAM_PROMPT_ECHO_OFF <text>,
//                                                          PAM_PROMPT_ECHO_ON, PAM_ERROR_MSG,
//                                                          PAM_TEXT_INFO, SUCCESS, FAILURE
//
// A fingerprint (pam_fprintd in the polkit-1 stack: stillwater-system-setup fingerprint on) talks
// before any prompt: PAM_TEXT_INFO says to touch the reader and the helper waits on fprintd; a miss
// is a PAM_ERROR_MSG, a match is SUCCESS. Out of tries (or time) it falls through to the password's
// prompt. PolkitView::waiting() is that state; scanMisses counts its misses.
//
// One thread with its own session-bus connection, one request on screen at a time (the
// rest queue). The state the UI draws is a PolkitView the thread publishes under a mutex
// and an eventfd (Host::fdWatch, then take()). A request is answered when it ends: the
// reply to BeginAuthentication is empty on success or a wrong password given up, and
// PolicyKit1.Error.Cancelled when the user cancels or polkitd withdraws it (so callers
// see "dismissed", which polkit-qt could not send).
//
// The agent registers for the logind session ($XDG_SESSION_ID), not this process: the
// shell may run outside the session's scope. Another agent already registered for it
// (the shell's, until it is gone) makes registered() false, and start() is tried again
// now and then. The helper: polkit 126+'s socket (/run/polkit/agent-helper.socket, a root service per
// connection) when it's there, else the setuid binary; $MYSHELL_POLKIT_HELPER runs that path instead (the tests').
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct sd_bus_message;

namespace stillwater::svc {

struct PolkitIdentity {
    std::string name, realName;  // login, GECOS name
    bool operator==(const PolkitIdentity &) const = default;
};

struct PolkitView {
    bool active = false, busy = false, echo = false;
    std::string actionId, message, prompt, errorText, infoText;
    std::vector<PolkitIdentity> identities;
    int identityIndex = 0;
    std::vector<std::pair<std::string, std::string>> details;
    uint32_t failures = 0;  // a wrong password: counts up, the UI shakes
    // A module that waits on the person rather than asking (pam_fprintd: "Place your finger on the
    // reader"): busy, no prompt yet, infoText says what to do. Each error it reports meanwhile
    // (a finger not recognised) counts up here, and the UI shakes.
    uint32_t scanMisses = 0;
    bool waiting() const { return busy && prompt.empty() && !infoText.empty(); }
    bool operator==(const PolkitView &) const = default;
};

class PolkitAgent {
public:
    PolkitAgent() = default;
    ~PolkitAgent() { stop(); }
    PolkitAgent(const PolkitAgent &) = delete;
    PolkitAgent &operator=(const PolkitAgent &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }
    bool registered() const { return registered_; }

    // On the compositor thread when fd() is readable: the latest view if it changed.
    bool take(PolkitView &out);

    void submit(const std::string &response);
    void cancel();
    void selectIdentity(int index);
    // Try to register again now and every 250 ms for 3 s: the agent that held the session
    // (the shell's) has just gone. Otherwise it tries every 2 s while it isn't registered.
    void retryNow();
    // While held no request is shown and none is begun (its helper would take the fingerprint reader
    // and the camera): the lock is up, or somebody else has the screen. The one on screen goes back
    // to the head of the queue; all of them come up when it's over.
    void hold(bool on);

    // Everything a request carries, as the bus delivers it (also the tests').
    struct Request;

private:
    struct Cmd {
        enum Kind { Submit, Cancel, Select, Retry, Hold } kind = Submit;
        std::string text;
        int index = 0;
    };
    void run();
    void post(Cmd c);
    void poke();
    friend struct AgentBus;

    std::thread thread_;
    std::mutex mu_;
    std::vector<Cmd> cmds_;
    PolkitView shared_;
    bool changed_ = false;
    std::atomic<bool> quit_{false}, registered_{false};
    int notify_ = -1, wake_ = -1;
};

}  // namespace stillwater::svc
