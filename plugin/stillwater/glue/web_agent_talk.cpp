// The web agent and the person talk (docs/web-agent.md "Talking with it"): WEB_AGENT_SAY <n> {"kind":"ask|hand|done","text":...,"choices":[...]},
// answered by EVENT:WEB_AGENT_HEARD <n> with {"text":...,"by":"typed|choice|voice"}, {"go":true}, {"none":"closed|timeout"} or {"refused":why}.
//   ask    a question, on a card at the top. The window stays the agent's. The card takes the keyboard only where nobody loses it: when the agent's
//          own window is in front, whose keys go nowhere. (Super+= goes there; so does the palette's "Answer the agent".)
//   hand   the window is the person's until Go on: a captcha, a sign-in
//   done   it is the person's again for good, back in its place; the pill offers a reply for a minute. A reply begins a new round in the same window
// By voice, if the person wants it (speech.conf `agent`, `agent_listen`): what it says is read out, and after a question the microphone goes on by
// itself; what was said is sent after a silence, unless the person touches the card. Only the person's hand starts the microphone otherwise.
#include "glue/web_agent_session.hpp"
#include "interface.hpp"
#include "shell_ui/prompts/agent_card.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"

#include "speech/config.hpp"
#include "util/config.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <unistd.h>
#include <utility>

namespace stillwater::iface {

using webagent::Say;

namespace {
constexpr int kPriority = 60;  // below any card that has to be answered
constexpr uint64_t kAnswerMs = 5 * 60 * 1000, kHandMs = 10 * 60 * 1000, kReplyMs = 60 * 1000;
constexpr uint64_t kSettleMs = 500;  // a click meant for what was there before the card
constexpr uint64_t kSilenceMs = 2500, kNobodyMs = 20 * 1000;

const char *titleOf(const Say &s) { return s.kind == Say::Ask ? "The agent asks" : s.kind == Say::Hand ? "The agent needs you" : s.ok ? "Done" : "The agent didn't get there"; }

bool canHear(const speech::Config &c) { return !speech::programAt(c.engine).empty() && !c.model.empty() && ::access(c.model.c_str(), R_OK) == 0; }

bool isStop(std::string s) {
    std::erase_if(s, [](unsigned char c) { return !std::isalpha(c); });
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s == "stop";
}
}  // namespace

bool Interface::webAgentRests() const { return webAgent_ && webAgent_->rest && webAgent_->say.kind == Say::Done; }

bool Interface::webAgentCardShown() const { return webAgent_ && webAgent_->talkCard && overlay_ && !overlay_->isHidden(webAgent_->talkCard); }

void Interface::webAgentTalk(uint32_t n, const std::string &request) {
    WebAgent &a = *webAgent_;
    if (!a.live || !a.ready) return;
    const auto no = [&](const std::string &why) { reply(a.conn, "EVENT:WEB_AGENT_HEARD " + std::to_string(n) + " {\"refused\":" + json::quote(why) + "}"); };
    if (a.stage != WebAgent::Idle) return no("one at a time");
    std::string why;
    const auto say = webagent::parseSay(request, why);
    if (!say) return no(why);
    if (!overlay_) return no("there is nothing to show it with");
    if (say->kind != Say::Done && ++a.questions > webagent::kMaxAsked) return no("that is enough questions for one task: go by what you know, or give up");
    const uint64_t now = host.timeMs();
    a.stage = WebAgent::Talking;
    a.say = *say, a.sayN = n, a.sayMs = now;
    a.sayUntil = now + (say->kind == Say::Ask ? kAnswerMs : say->kind == Say::Hand ? kHandMs : kReplyMs);
    a.rest = say->kind != Say::Ask;
    a.listen = WebAgent::Quiet, a.wantKeys = false;
    host.info("web agent: " + std::string(say->kind == Say::Ask ? "asks" : say->kind == Say::Hand ? "hands over" : "has an answer"));
    if (a.rest) {
        host.windowInput(a.win, MS_WINDOW_INPUT_LEAVE);
        webAgentPageOnly();  // with its address bar again
        if (say->kind == Say::Done) agentScatter(false);
        webAgentVeil();
        privacyRebuild();
    }
    const speech::Config c = speech::load(accountConfigPath("speech.conf"));
    if (c.agent || speech_.reader()) {
        std::string words = say->text;
        for (size_t i = 0; i < say->choices.size(); ++i) words += (i ? "\nor " : "\n") + say->choices[i];
        speech_.read(titleOf(*say), words);
    }
    if (say->kind == Say::Ask && c.agentListen && canHear(c)) a.listen = WebAgent::Waiting;
    if (say->kind != Say::Done) {
        webAgentTalkOpen(false);
        overlay_->focus(0), a.sayOn = 0;  // (the tick gives it the keyboard where it may)
    }
    if (a.timer) host.timerCancel(a.timer);
    a.timer = host.timerStart(150, false);
    webAgentPill();
}

// The card, made if it isn't there, with the keyboard; `reveal`: also where the cards are hidden (the pill stands for it then).
void Interface::webAgentTalkOpen(bool reveal) {
    if (!webAgent_ || webAgent_->stage != WebAgent::Talking || !overlay_) return;
    WebAgent &a = *webAgent_;
    const Window *front = world.focused();
    a.sayOn = front ? front->id : 0;
    if (!a.talkCard) {
        const speech::Config c = speech::load(accountConfigPath("speech.conf"));
        const auto w = world.windows.find(a.win);
        ui::AgentCardSpec spec;
        spec.kind = a.say.kind == Say::Ask ? ui::AgentCardSpec::Ask : a.say.kind == Say::Hand ? ui::AgentCardSpec::Hand : ui::AgentCardSpec::Done;
        spec.title = titleOf(a.say), spec.text = a.say.text, spec.choices = a.say.choices;
        spec.voice = spec.kind != ui::AgentCardSpec::Hand && canHear(c);
        spec.show = w != world.windows.end() && !w->second.output && w->second.workspace != world.workspaces.active;
        if (spec.kind == ui::AgentCardSpec::Hand)
            spec.note = "Its window is yours until you press Go on; it reads and does nothing meanwhile. Those are its words: look at the page yourself before you type a password there.";
        a.talk = std::make_shared<ui::AgentCard>(std::move(spec), [this, serial = a.serial](const std::string &what, const std::string &text) { webAgentHeard(serial, what, text); });
        a.talk->setTold(c.agent || speech_.reader());
        a.talkMs = host.timeMs();
        a.talkCard = overlay_->show(a.talk.get(), ui::Backdrop::Transparent, 0.f, kPriority, false);
        a.sayUntil = std::max(a.sayUntil, a.talkMs + kAnswerMs);
    }
    if (reveal && overlay_->isHidden(a.talkCard)) overlay_->reveal(a.talkCard);
    overlay_->focus(a.talkCard);
    webAgentPill();
    speechPill();
}

// `quiet`: what is read out ends with it.
void Interface::webAgentTalkClose(WebAgent &a, bool quiet) {
    a.listen = WebAgent::Quiet;
    if (speech_.dictating() == SpeechPart::kCard) speech_.dictateEnd();
    if (quiet && a.stage == WebAgent::Talking && speech_.reading()) speech_.readStop();
    if (overlay_ && a.talkCard) overlay_->close(a.talkCard);
    a.talkCard = 0;
    if (a.talk) talkRetired_ = std::exchange(a.talk, nullptr);  // (this may run in its own callback)
    speechPill();
}

void Interface::webAgentTalkPill() {
    const WebAgent &a = *webAgent_;
    if (webAgentCardShown()) return agentPillShow("", false);
    if (a.say.kind == Say::Ask) return agentPillShow("The agent asks: " + a.say.text, false, "Answer");
    if (a.say.kind == Say::Hand) return agentPillShow("Its window is yours: " + a.say.text, false, "Open");
    agentPillShow((a.say.ok ? "Done: " : "Didn't get there: ") + a.say.text, false, "Reply", true);
}

void Interface::webAgentPillPressed(bool cross) {
    if (!webAgent_) return;
    if (webAgent_->stage != WebAgent::Talking) return webAgentEnd("stopped", false);
    if (cross) webAgentHeard(webAgent_->serial, "close", "");
    else webAgentTalkOpen();
}

void Interface::webAgentTalkTick() {
    WebAgent &a = *webAgent_;
    const uint64_t now = host.timeMs();
    if (now > a.sayUntil) return webAgentHeard(a.serial, "timeout", "");
    if (!a.talk || !overlay_) return;
    // The keyboard: the card's while the agent's window is in front, as no key gets into that; not before the question was read out, or the
    // screen reader would speak over it. The person goes to another window: that one's.
    const Window *front = world.focused();
    const uint64_t on = front ? front->id : 0;
    const bool speaking = speech_.reading();
    if (on != a.sayOn && !speaking) {
        if (on == a.win && a.say.kind == Say::Ask) a.wantKeys = true;
        else if (overlay_->focused() == a.talkCard) overlay_->focus(0);
        a.sayOn = on;
    }
    if (a.wantKeys && !speaking && !overlay_->modalUp()) a.wantKeys = false, overlay_->focus(a.talkCard);

    const bool dictating = speech_.dictating() == SpeechPart::kCard;
    if (a.listen == WebAgent::Waiting && !speaking && !dictating) {
        a.listen = WebAgent::Listening;
        a.voiceMs = now, a.voiced = a.talk->text().size();
        speech_.dictate(SpeechPart::kCard);
    } else if (a.listen == WebAgent::Listening) {
        const size_t has = a.talk->text().size();
        if (!dictating) a.listen = WebAgent::Quiet;  // it couldn't, or was stopped
        else if (!speech_.waiting() || has != a.voiced) a.voiceMs = now, a.voiced = has;
        else if (now - a.voiceMs > (has ? kSilenceMs : kNobodyMs)) a.listen = has ? WebAgent::Sending : WebAgent::Quiet, speech_.dictateEnd();
    } else if (a.listen == WebAgent::Sending && !dictating) {
        return webAgentHeard(a.serial, "voice", a.talk->text());
    }
    a.talk->setVoice(speech_.step(), dictating);
    if (const std::string s = speech_.step() + (dictating ? "+" : ""); s != talkStep_) talkStep_ = s, overlay_->damage(a.talkCard);
}

void Interface::webAgentDictated(const std::string &text) {
    if (!webAgent_ || !webAgent_->talk) return speech_.dictateEnd();
    webAgent_->talk->heard(text);
    if (overlay_) overlay_->damage(webAgent_->talkCard);
}

// What the person did on the card; "voice" and "timeout" are the tick's.
void Interface::webAgentHeard(uint64_t serial, const std::string &what, const std::string &text) {
    if (!webAgent_ || webAgent_->serial != serial || webAgent_->stage != WebAgent::Talking) return;
    WebAgent &a = *webAgent_;
    const uint64_t now = host.timeMs();
    if (what == "touched" || what == "mic") {
        a.sayUntil = std::max(a.sayUntil, now + kAnswerMs);
        a.listen = WebAgent::Quiet;  // they have it in hand
        if (what == "mic") {
            if (speech_.dictating()) speech_.dictateEnd();
            else speech_.dictate(SpeechPart::kCard);
        }
        return;
    }
    if (what == "fold") return webAgentTalkClose(a, false), webAgentPill();
    if (what == "show") {
        const auto w = world.windows.find(a.win);
        if (w != world.windows.end()) host.setMinimized(a.win, false), host.activate(a.win);
        return;
    }
    if (what == "stop" || ((what == "answer" || what == "voice") && isStop(text))) return webAgentEnd("stopped", false);
    if ((what == "choice" || what == "go") && now - a.talkMs < kSettleMs) return;
    const bool done = a.say.kind == Say::Done, answered = what == "answer" || what == "choice" || what == "voice" || what == "go";
    webAgentTalkClose(a, answered || !done);
    a.stage = WebAgent::Idle;
    if (answered || a.say.kind == Say::Ask) {
        a.rest = false;
        // The limits are for its work, not for the person's thinking; a reply to an answer is a task of its own.
        if (done) a.acts = a.questions = 0, a.startedMs = now, a.iconsOk = a.tabsOk = false;
        else a.startedMs += now - a.sayMs;
        a.tabs = {}, a.title.clear();  // the person had it: what is there now is what they give
        webAgentPageOnly();
        webAgentGather();
        webAgentVeil();
        privacyRebuild();
    }
    host.info("web agent: " + std::string(answered ? "answered" : what == "timeout" ? "no answer" : "the question was closed"));
    webAgentPill();
    reply(a.conn, "EVENT:WEB_AGENT_HEARD " + std::to_string(a.sayN) + " " +
                      (what == "go" ? std::string("{\"go\":true}")
                       : answered  ? "{\"text\":" + json::quote(webagent::plainLine(text, ui::AgentCard::kMost)) + ",\"by\":\"" + (what == "answer" ? "typed" : what) + "\"}"
                                   : "{\"none\":\"" + std::string(what == "timeout" ? "timeout" : "closed") + "\"}"));
}

// msg plugin webagent: how it stands; `talk open|close|fold|go|choose <n>|reply <text>`: test runs, where nothing is drawn.
std::string Interface::webAgentTalkMsg(const std::string &arg) {
    if (!webAgent_ || webAgent_->stage != WebAgent::Talking) return arg.empty() ? "" : "it says nothing now";
    const WebAgent &a = *webAgent_;
    if (arg.empty()) {
        std::ostringstream o;
        o << "\ntalking: " << (a.say.kind == Say::Ask ? "ask" : a.say.kind == Say::Hand ? "hand" : "done") << " \"" << a.say.text << "\", " << a.say.choices.size() << " choices, card "
          << (webAgentCardShown() ? "up" : a.talkCard ? "hidden" : "none") << (a.talkCard && overlay_ && overlay_->focused() == a.talkCard ? " with the keyboard" : "") << ", field \"" << (a.talk ? a.talk->text() : "") << "\""
          << (a.listen == WebAgent::Quiet ? "" : ", listens by itself") << (a.rest ? ", its window is the person's" : "");
        return o.str();
    }
    const uint64_t serial = a.serial;
    if (arg == "open") webAgentTalkOpen();
    else if (arg == "close" || arg == "go" || arg == "fold") webAgentHeard(serial, arg, "");
    else if (arg.rfind("choose ", 0) == 0) {
        const size_t i = size_t(std::atoi(arg.c_str() + 7));
        if (i < a.say.choices.size()) webAgentHeard(serial, "choice", std::string(a.say.choices[i]));
    } else if (arg.rfind("reply ", 0) == 0) webAgentHeard(serial, "answer", arg.substr(6));
    else return "talk open|close|fold|go|choose <n>|reply <text>";
    return "ok";
}

}  // namespace stillwater::iface
