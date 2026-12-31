// One session of the web agent, as the broker keeps it: glue/web_agent_glue.cpp (its acts), glue/web_agent_talk.cpp (what it says and is told).
#pragma once

#include "interface.hpp"
#include "shell_ui/prompts/agent_card.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"

#include "glue/capture_program.hpp"
#include "parts/web_agent.hpp"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace stillwater::iface {

using webagent::Act;
using webagent::Box;
using webagent::Item;

inline constexpr double kGain = 12;  // more than any seen: the first scroll is short rather than too far

// A window of the person's own that it was given, and the app of that. It is in one at a time.
struct AgentApp {
    std::string app, appName, scope;     // its desktop id, its name, the systemd scope it was started in
    std::string start;                   // a browser: the address it was opened at
    bool chrome = false, follow = false; // Chrome's family; whether its dialogs are its window's too
    bool full = false;                   // a browser window the person had open, with tabs and all: only its page is seen (webAgentPageOnly)
    webagent::Tabs tabs;
    bool opened = false;                 // the agent opened it: it may close it again
    std::set<uint64_t> before;           // windows there before it was started
    uint64_t own = 0;                    // the window, once it is known
    uint64_t goneMs = 0;
    webagent::Hands hands;
};

struct WebAgent : AgentApp {  // (the one it is in)
    ms_handle conn = 0;
    uint64_t serial = 0;  // tells an answer meant for the session before this one
    std::string task, model;
    bool live = false, pictures = false, ready = false, background = false;
    std::shared_ptr<ui::NoticeContent> content;  // the card that is up: the first one, or about an act
    uint64_t card = 0, askedMs = 0;
    int64_t since = 0;
    uint64_t startedMs = 0;
    ms_handle timer = 0, process = 0;

    uint64_t win = 0;                    // the window it is on: the newest of its browser's
    std::map<uint64_t, bool> judged;     // windows seen: whether the browser's
    webagent::Page page;
    std::vector<uint8_t> px;             // the picture the page was read from
    std::shared_ptr<capture::Fd> file;   // the same, as the job has it
    int w = 0, h = 0;
    ms_rect seen{}, all{};               // in the window's logical px: what the window and its pop-ups took up then, and what the picture has (seen or more)
    int winW = 0, winH = 0;              // the window's own size then
    double scale = 1, gain = kGain;      // px a unit of scroll moves the page, measured as it goes
    bool measured = false;
    double less = 0;                     // the last one moved it less than it should have: by so much a unit
    webagent::Change sofar;              // of a scroll that goes on

    // More than one window (glue/web_agent_windows.cpp), for a task with an app of the person's own:
    std::vector<AgentApp> given;         // the others it was given, the last one it was in at the end
    std::vector<uint64_t> named;         // the windows it was told of: w1 is the first
    std::set<std::string> turnedDown;    // what the person said no to: not asked again
    std::string askKey, askWhose;        // what the card that is up is about; the window or app of it
    uint64_t leaving = 0;                // the window it was in, until the next one is there
    bool silent = false;                 // it goes back by itself, as its window was closed: no act to answer
    std::pair<uint32_t, std::string> queued;  // an act that came meanwhile
    uint64_t closing = 0;                // the window an act closes
    bool settled = false;                // it is past its first window: the view stays where the person is
    uint64_t heldMs = 0;
    uint64_t hintMs = 0;                 // the person pressed on its window, which is under the veil
    std::string step;                    // what the pill says
    std::optional<Act> after;            // it is pointed at first, for its name: then this
    bool iconsOk = false;                // the person said yes to icons without a name, all of this task's
    bool tabsOk = false;                 // ... and to closing the tabs its clicks opened
    std::string title;                   // of its window as the act began
    uint64_t ledMs = 0;                  // until then another page may still come of what it did
    bool stranger = false;               // the card is about a page that came by itself
    uint64_t bareMs = 0;                 // since when its browser window shows the page alone
    std::string allowed;                 // what the person was asked about this act (said in the answer, for the history)
    bool secret = false;                 // the page asks for a password or a card, before the act or after it

    enum Stage { Idle, Asking, Held, Lifting, Settling, Reading, Talking, Opening } stage = Idle;
    int acts = 0;
    uint32_t n = 0;                      // the act's number
    Act act;
    uint64_t actMs = 0, quietMs = 0, minMs = 0, quietFor = 0, maxMs = 0;
    uint64_t clickedMs = 0;              // its last click: what may open a window
    double asked = 0;                    // the scroll sent
    bool switched = false;               // a window opened or closed since the last answer
    uint32_t cursor = 0;

    // Talking (glue/web_agent_talk.cpp): what it said to the person, and their answer on the way.
    webagent::Say say;
    uint32_t sayN = 0;
    uint64_t sayMs = 0, sayUntil = 0;    // since when; when it is over without an answer
    int questions = 0;                   // of this task
    bool rest = false;                   // its window is the person's meanwhile: no sheet, no act
    std::shared_ptr<ui::AgentCard> talk;
    uint64_t talkCard = 0, talkMs = 0;   // since when the card is there
    uint64_t sayOn = 0;                  // the window in front, as last seen
    bool wantKeys = false;               // the card is to have the keyboard once it can
    enum { Quiet, Waiting, Listening, Sending } listen = Quiet;  // the microphone by itself, after the question was read out
    uint64_t voiceMs = 0;                // when something was last heard
    size_t voiced = 0;                   // how much the field had then
};

}  // namespace stillwater::iface
