// The polkit prompt, served and drawn here (shell_ui/prompts/polkit_ui.hpp, services/polkit_agent.hpp):
// the plugin is the session's authentication agent and draws "authentication required"
// itself, as a card on the critical overlay (ui/overlay_glue.cpp). The shell is told (EVENT:SHELL_FLAG skia_polkit 1) once this process is the
// registered agent: its own PolkitOverlay.qml then stays shut. If the shell's agent got
// there first, ours stays unregistered, the flag stays 0 and the shell's overlay serves.
#include "interface.hpp"

#if defined(MYSHELL_HAVE_SKIA) && defined(MYSHELL_HAVE_SDBUS)

#include "services/polkit_agent.hpp"
#include "util/account_mirror.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/prompts/polkit_ui.hpp"
#include "ui/skia_gpu.hpp"

namespace stillwater::iface {

void Interface::polkitStart() {
    if (!overlay_) return;  // overlayStart(): needs the Skia GPU
    if (!polkitPrompt_) {
        polkitPrompt_ = new ui::PolkitPrompt(host, *overlay_);
        polkitPrompt_->setHandler([this](const ui::PolkitPromptAction &a) {
            using K = ui::PolkitPromptAction;
            // Another account's request: the answer goes to its agent (its session's agent).
            if (polkitRemote_) {
                auto it = agents_.find(polkitRemote_);
                if (it == agents_.end() || !it->second.conn) return;
                if (a.kind == K::Submit) reply(it->second.conn, "EVENT:AGENT_POLKIT submit " + stillwater::mirror::base64(a.text));
                else if (a.kind == K::Cancel) reply(it->second.conn, "EVENT:AGENT_POLKIT cancel");
                else reply(it->second.conn, "EVENT:AGENT_POLKIT select " + std::to_string(a.index));
                return;
            }
            if (!polkitAgent_) return;
            if (a.kind == K::Submit) polkitAgent_->submit(a.text);
            else if (a.kind == K::Cancel) polkitAgent_->cancel();
            else polkitAgent_->selectIdentity(a.index);
        });
    }
    if (!polkitAgent_) {
        auto a = std::make_unique<svc::PolkitAgent>();
        if (a->start()) {
            polkitWatch_ = host.fdWatch(a->fd());
            if (polkitWatch_) polkitAgent_ = std::move(a), polkitHold();
            else host.error("polkit: this core can't watch fds; no authentication agent");
        }
    }
    polkitFlag_ = false;  // said again by skiaBarSync
}

// The shell exited: the agent it held (if it won the race) is gone; ours tries again at once.
bool Interface::polkitRetry() {
    if (!polkitAgent_ || polkitAgent_->registered()) return false;
    polkitAgent_->retryNow();
    return true;
}

void Interface::polkitHold() {
    if (polkitAgent_) polkitAgent_->hold(awayHeld_);
}

void Interface::polkitStop() {
    if (polkitWatch_) host.fdUnwatch(polkitWatch_);
    polkitWatch_ = 0;
    polkitAgent_.reset();  // answers what is pending (cancelled), unregisters, joins its thread
    delete polkitPrompt_;
    polkitPrompt_ = nullptr;
    if (polkitFlag_) broadcast("EVENT:SHELL_FLAG skia_polkit 0");
    polkitFlag_ = false;
}

void Interface::polkitShowAgent() {
    if (!polkitPrompt_) return;
    auto it = agents_.find(ownerUid());
    const bool mine = it != agents_.end() && it->second.polkit && it->second.polkit->active;
    if (mine) {
        polkitRemote_ = it->first;
        polkitPrompt_->setView(*it->second.polkit);
    } else if (polkitRemote_) {  // the request stays with its agent; it comes back with its account
        polkitRemote_ = 0;
        polkitPrompt_->setView({});
    }
}

void Interface::polkitDrain() {
    if (!polkitAgent_) return;
    svc::PolkitView v;
    if (polkitAgent_->take(v) && polkitPrompt_ && !polkitRemote_) polkitPrompt_->setView(v);
    skiaBarSync();  // the flag follows the registration
}

void Interface::polkitSync() {
    const bool on = polkitPrompt_ && polkitAgent_ && polkitAgent_->registered();
    if (polkitAgent_ && polkitAgent_->registered() != polkitLogged_) {
        polkitLogged_ = polkitAgent_->registered();
        host.info(polkitLogged_ ? "polkit: this is the session's authentication agent (the core draws the prompt)"
                                : "polkit: another agent holds the session (the shell's); retrying");
    }
    if (on != polkitFlag_) {
        polkitFlag_ = on;
        broadcast(std::string("EVENT:SHELL_FLAG skia_polkit ") + (on ? "1" : "0"));
    }
}

std::string Interface::polkitMsg(std::string_view arg) {
    if (!polkitPrompt_) return "no polkit prompt (the Skia bar is off)";
    // A made-up prompt could stand over a real one and lend it its words: test runs only.
    if (!arg.empty() && !host.testInput()) return "test runs only (MYSHELL_CORE_TEST_INPUT=1)";
    if (arg == "test") {  // the prompt without polkitd
        svc::PolkitView v;
        v.active = true;
        v.actionId = "org.freedesktop.policykit.exec";
        v.message = "Authentication is needed to run '/usr/bin/true' as the super user";
        v.identities = {{"akhil", "Akhil"}, {"root", "root"}};
        v.details = {{"program", "/usr/bin/true"}, {"command_line", "pkexec /usr/bin/true --with --many --arguments"}};
        v.prompt = "Password:";
        polkitPrompt_->setView(v);
        return "test prompt up";
    }
    if (arg == "wrong") {
        svc::PolkitView v;
        v.active = true;
        v.actionId = "org.freedesktop.policykit.exec";
        v.message = "Authentication is needed to run '/usr/bin/true' as the super user";
        v.identities = {{"akhil", "Akhil"}};
        v.prompt = "Password:";
        v.errorText = "That didn't work. Try again.";
        v.failures = 1;
        polkitPrompt_->setView(v);
        return "test prompt up, wrong password";
    }
    if (arg == "finger" || arg == "finger miss") {  // pam_fprintd waiting on the reader (a miss: shakes)
        svc::PolkitView v;
        v.active = true;
        v.busy = true;
        v.actionId = "org.freedesktop.policykit.exec";
        v.message = "Authentication is needed to run '/usr/bin/true' as the super user";
        v.identities = {{"akhil", "Akhil"}};
        v.infoText = "Place your right index finger on FocalTech FT9366 (RTS5811)";
        if (arg == "finger miss") v.errorText = "Failed to match fingerprint", v.scanMisses = 1;
        polkitPrompt_->setView(v);
        return arg == "finger" ? "test prompt up, waiting on the reader" : "test prompt up, a finger missed";
    }
    if (arg == "close") return polkitPrompt_->setView({}), "closed";
    return std::string("polkit agent: ") + (polkitAgent_ && polkitAgent_->registered() ? "registered" : "not registered") + ", prompt " +
           (polkitPrompt_->isOpen() ? "open" : "closed") + ", flag " + (polkitFlag_ ? "1" : "0") + (awayHeld_ ? ", requests held" : "");
}

bool Interface::polkitTimer(ms_handle t) { return polkitPrompt_ && polkitPrompt_->timer(t); }

}  // namespace stillwater::iface

#else

namespace stillwater::iface {
void Interface::polkitStart() {}
void Interface::polkitStop() {}
void Interface::polkitHold() {}
void Interface::polkitDrain() {}
void Interface::polkitSync() {}
std::string Interface::polkitMsg(std::string_view) { return "no Skia or sd-bus in this build"; }
bool Interface::polkitTimer(ms_handle) { return false; }
bool Interface::polkitRetry() { return false; }
void Interface::polkitShowAgent() {}
}  // namespace stillwater::iface

#endif
