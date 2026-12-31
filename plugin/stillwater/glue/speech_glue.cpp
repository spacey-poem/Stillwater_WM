// Reading out and dictation as the person asks for them (parts/speech_part.*, docs/speech.md): the shortcuts (Super+Alt+S: the screen
// reader, as in GNOME; reading a window and dictation have no key until one is set in Settings > Keyboard), the pill, speech.conf, and the
// words of a window, which are read off its picture by stillwater-capture as for the web agent: any app's, whether or not it is on the
// accessibility bus. A window hidden from captures isn't read, nor anything while the screen is locked.
#include "interface.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "shell_ui/prompts/notify_ui.hpp"

#include "glue/capture_program.hpp"
#include "parts/web_agent.hpp"
#include "speech/config.hpp"
#include "util/account.hpp"
#include "util/config.hpp"

#include <cmath>
#include <cstdlib>
#include <sstream>

namespace stillwater::iface {

std::string besideCore(const std::string &name);  // cast_pick_glue.cpp
std::string canonicalPath(const std::string &p);

SpeechPart::Needs Interface::speechNeeds() {
    SpeechPart::Needs n;
    n.program = [this](const std::string &name) {
        if (host.testInput())
            if (const char *dir = std::getenv("STILLWATER_SPEECH_DIR"); dir && *dir) return canonicalPath(std::string(dir) + "/" + name);
        return besideCore(name);
    };
    n.changed = [this] { speechPill(); };
    n.type = [this](uint64_t win, const std::string &text) {
        if (win == SpeechPart::kCard) return webAgentDictated(text);
        const auto w = world.windows.find(win);
        if (w == world.windows.end() || !w->second.mapped()) return speech_.dictateEnd();
        // (The window keeps getting it while the person looks something up in another one.)
        for (size_t i = 0; i < text.size();) host.windowInput(win, MS_WINDOW_INPUT_KEY, 0, 0, webagent::nextKeysym(text, i), 0, true);
    };
    n.tell = [this](const std::string &title, const std::string &why) {
        host.warn("speech: " + why);
        notifyLocal("Speech", title, why, "audio-input-microphone");
    };
    return n;
}

// What speech.conf says, as it changes (housekeeping).
void Interface::speechLook() {
    if (greeterMode() || ownerUid() != primaryUid()) return;
    speech_.setReader(speech::load(accountConfigPath("speech.conf")).reader);
}

void Interface::speechReader(bool on) {
    speech::Config c = speech::load(accountConfigPath("speech.conf"));
    if (c.reader != on) c.reader = on, speech::save(c, accountConfigPath("speech.conf"));
    speech_.setReader(on);
}

// After every hook.
void Interface::speechSync() {
    speech_.hold(host.sessionLocked(), !deskShown_);
    if (lockReader_ != int(speech_.reader())) {
        lockReader_ = speech_.reader();
        for (const auto &[conn, c] : clients_)
            if (lockClient(conn)) host.sendLine(conn, lockReader_ ? "EVENT:READER on" : "EVENT:READER off");
    }
    const Window *w = world.focused();
    speech_.setFront(w ? w->pid : 0);
    speechShell();
}

// LOCK_SAYS now|after <words>, LOCK_READER (Super+Alt+S there): the lock screen's only.
void Interface::lockSpeech(ms_handle conn, const std::string &cmd, const std::string &rest) {
    if (!lockClient(conn) || greeterMode()) return;
    if (cmd == "LOCK_READER") return speechReader(!speech_.reader());
    const bool after = rest.rfind("after ", 0) == 0;
    if (!after) lockSaid_.clear();
    if (lockSaid_.size() < 8) lockSaid_.emplace_back(rest.substr(std::min(rest.find(' ') + 1, rest.size())), after);
}

// The palette and Alt+Tab aren't on the accessibility bus: their words are given to the reader (parts/shell_words.*).
void Interface::speechShell() {
    // The popout the keyboard is in.
    ui::PopoutKeys *keys = nullptr;
    std::string title;
    const auto in = [&](auto *p, const auto &name) {
        if (!keys && p && p->isOpen() && p->keys().active()) keys = &p->keys(), title = name();
    };
    if (speech_.reader()) {
        in(notifyCenter_, [&] { return std::string("Notifications") + (notifyCenter_->count() ? ", " + std::to_string(notifyCenter_->count()) : ""); });
        in(shortcutsUi_, [] { return std::string("Shortcuts"); });
        in(skiaControl_, [&] { return skiaControl_->tabName(); });
    }
    const uint64_t card = overlay_ && speech_.reader() ? overlay_->focused() : 0;
    const Spoken now = !speech_.reader() ? Spoken::None : host.sessionLocked() ? Spoken::Lock : card ? Spoken::Card : paletteUiOpen() ? Spoken::Palette : switcher_.active ? Spoken::Switcher : keys ? Spoken::Popout : Spoken::None;
    const Window *front = world.focused();
    const auto titled = [&](uint64_t id) {
        const auto w = world.windows.find(id);
        return w == world.windows.end() ? std::string() : !w->second.title.empty() ? w->second.title : w->second.appId;
    };
    if (now != spoken_) {
        const Spoken was = std::exchange(spoken_, now);
        // Back where it was opened from, no app says anything by itself.
        if (now == Spoken::None) {
            if (!speech_.reader()) speech_.shellGone();  // turned off: it says so itself
            else if (was == Spoken::Lock) speech_.shellGone("Unlocked. " + (front ? titled(front->id) : ""));
            else if (was != Spoken::Switcher) speech_.shellGone(front && front->id == spokenFrom_ ? "Closed. " + titled(front->id) : "");
            else speech_.shellGone(titled(switcherTook_));
        }
        paletteWords_.end(), popoutWords_.end(), cardTeller_.end(), switcherSaid_.clear();
        if (was == Spoken::Lock) lockSaid_.clear();
        spokenFrom_ = front ? front->id : 0;
        if (now == Spoken::Lock) speech_.shellSays({});  // the apps are silent from here on
    }
    if (now == Spoken::Lock) {
        if (!speech_.ready()) return;  // it is on its way
        for (const auto &[words, after] : std::exchange(lockSaid_, {})) speech_.shellSays(words, after);
    } else if (now == Spoken::Card) {
        if (const std::string s = cardTeller_.look(card, overlay_->focusedContent()->words()); !s.empty()) speech_.shellSays(s);
    } else if (now == Spoken::Palette && palette_) {
        if (const std::string s = paletteWords_.look(*palette_, *paletteModel_); !s.empty()) speech_.shellSays(s);
    } else if (now == Spoken::Popout) {
        // (One just opened by a key has no control in hand before its first frame.)
        const auto n = keys->held();
        if (const std::string s = n ? popoutWords_.look(title, keys->intro(), *n) : std::string(); !s.empty()) speech_.shellSays(s);
    } else if (now == Spoken::Switcher) {
        const uint64_t id = switcher_.list[size_t(switcher_.index)];
        const auto w = world.windows.find(id), from = world.windows.find(switcher_.origin);
        if (w == world.windows.end()) return;
        std::string where;
        const uint32_t ws = w->second.workspace, n = fixedOf(ws);
        if (from == world.windows.end() || from->second.workspace != ws)
            where = n == kGameFixed ? "game workspace" : n == kAgentFixed ? "the agent's workspace" : n ? "workspace " + std::to_string(n) : !ws ? "home" : "another workspace";
        const auto cat = apps_ ? apps_->get() : nullptr;
        const svc::AppEntry *app = cat ? cat->findLoose(w->second.appId) : nullptr;
        std::string s = switcherWords(w->second.title, app ? app->name : w->second.appId, where, switcher_.index, int(switcher_.list.size()));
        if (s != switcherSaid_) speech_.shellSays(switcherSaid_ = s);
    }
}

void Interface::speechPill() {
#ifdef MYSHELL_HAVE_SKIA
    speechPillShow(webAgentCardShown() ? "" : speech_.step());  // (the agent's card says it itself)
#endif
}

// The window's words from top to bottom, a line on the screen a line, joined where a paragraph goes on.
void Interface::speechRead(uint64_t id) {
    const auto it = world.windows.find(id);
    if (it == world.windows.end() || !it->second.mapped() || host.sessionLocked() || !deskShown_) return;
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    if (const OutputInfo *o = world.extraOutput(it->second.output)) scale = o->scale;
    const auto no = [this](const std::string &why) { speech_.read(why, {}); };  // told by the voice: whoever asked listens
    if (!host.windowRead(id, px, w, h, scale) || w <= 0 || h <= 0 || px.size() < size_t(w) * size_t(h) * 4) return no("This window can't be read");
    auto file = std::make_shared<capture::Fd>(capture::fileOf(px.data(), size_t(w) * size_t(h) * 4));
    if (!*file) return;
    std::ostringstream line;
    line << "look " << scale << ' ' << w << ' ' << h << " 0 0 0 0 0";
    const uint64_t turn = ++speechTurn_;
    const std::string title = it->second.title.empty() ? it->second.appId : it->second.title;
    captureJob(line.str(), {file->fd}, [this, turn, title, w, h, file, no](capture::Heard &heard) {
        if (turn != speechTurn_) return;  // stopped, or another was asked for
        std::istringstream said(heard.line);
        std::string what;
        int rows = 0, dy = 0;
        said >> what >> rows >> dy;
        const std::string text = heard.what == capture::Heard::Line && what == "looked" ? capture::bytesOf(heard.files[0], 1 << 20) : std::string();
        webagent::Page page;
        webagent::Change change;
        if (what != "looked" || said.fail() || (rows && text.empty()) || !page.take(text, rows, dy, w, h, change)) return no("This window can't be read");
        const std::string out = webagent::aloud(page.items());
        speech_.read(title, out.empty() ? "There is no text in it." : out);
    });
}

bool Interface::speechAct(std::string_view what) {
    if (what == "reader_toggle") speechReader(!speech_.reader());
    else if (what == "read_window") {
        ++speechTurn_;
        if (speech_.reading()) speech_.readStop();
        else if (const Window *w = world.focused()) speechRead(w->id);
    } else if (what == "dictate") {
        if (speech_.dictating()) speech_.dictateEnd();
        else if (const Window *w = world.focused()) speech_.dictate(w->id);
    } else return false;
    return true;
}

// The pill's Stop.
void Interface::speechStop() {
    if (speech_.dictating()) speech_.dictateEnd();
    else ++speechTurn_, speech_.readStop();
}

// msg plugin speech [stop | read | dictate | reader on|off]: on a live session only what stops it and what tells of it (liveCommand).
std::string Interface::speechCommand(std::string_view arg) {
    if (arg == "stop") speechStop();
    else if (arg == "read") speechAct("read_window");
    else if (arg == "dictate") speechAct("dictate");
    else if (arg == "reader on" || arg == "reader off") speechReader(arg == "reader on");
    else if (!arg.empty()) return "speech [stop|read|dictate|reader on|off]";
#ifdef MYSHELL_HAVE_SKIA
    return speech_.status() + "\npill " + speechPillMsg();
#else
    return speech_.status();
#endif
}

}  // namespace stillwater::iface
