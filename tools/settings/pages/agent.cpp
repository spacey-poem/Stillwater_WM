// Automation > Agent: which model decides for the agent (docs/web-agent.md): the `claude` command, or a server that speaks OpenAI's chat
// completions. Kept as a sealed setting (util/agent_model.hpp). The key goes straight to stillwater-web-agent, which alone can read
// it, and which also tries the model out (--check): this program asks no server anything.
// Below it the history: what the agent read and did, task by task (util/agent_history.hpp; that program writes it).

#include "app.hpp"
#include "util/agent_model.hpp"

#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::DiskCleanup;
using stillwater::svc::monoMs;
namespace am = stillwater::agent_model;
namespace history = stillwater::agent_history;

namespace {

std::string agentProgram() {
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    std::string dir(exe, size_t(std::max<ssize_t>(n, 0)));
    dir = dir.substr(0, dir.rfind('/'));
    for (const char *at : {"/stillwater-web-agent", "/../web-agent/stillwater-web-agent"})  // installed, a build tree
        if (::access((dir + at).c_str(), X_OK) == 0) return dir + at;
    return {};
}

// `args` for that program; `input` on its standard input. Its exit status, and the line it says.
int ask(const std::vector<std::string> &args, const std::string &input, std::string &said) {
    const std::string program = agentProgram();
    if (program.empty()) return said = "stillwater-web-agent isn't installed", -1;
    int in[2], out[2];
    if (::pipe2(in, O_CLOEXEC) != 0) return -1;
    if (::pipe2(out, O_CLOEXEC) != 0) return ::close(in[0]), ::close(in[1]), -1;
    std::vector<char *> argv{const_cast<char *>(program.c_str())};
    for (const std::string &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in[0], 0);
    posix_spawn_file_actions_adddup2(&files, out[1], 1);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, program.c_str(), &files, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    ::close(in[0]), ::close(out[1]);
    if (rc == 0 && !input.empty()) (void)!::write(in[1], input.data(), input.size());  // a key: less than a pipe holds
    ::close(in[1]);
    char buf[1024];
    for (ssize_t n; rc == 0 && ((n = ::read(out[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR));)
        if (n > 0 && said.size() < 4096) said.append(buf, size_t(n));
    ::close(out[0]);
    int status = -1;
    if (rc == 0) ::waitpid(pid, &status, 0);
    said = said.substr(0, said.find('\n'));
    return rc == 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

const std::vector<Segment> &providers() {
    static const std::vector<Segment> s = {{"claude", "Claude"}, {"openai", "OpenAI-compatible"}};
    return s;
}

std::string clockText(int64_t ms) {
    const std::time_t t = std::time_t(ms / 1000), n = std::time(nullptr);
    std::tm tm{}, now{};
    localtime_r(&t, &tm), localtime_r(&n, &now);
    char b[32];
    std::strftime(b, sizeof b, tm.tm_yday == now.tm_yday && tm.tm_year == now.tm_year ? "Today, %H:%M" : "%e %b, %H:%M", &tm);
    return b[0] == ' ' ? b + 1 : b;
}

std::string tookText(int64_t ms) {
    const int64_t s = std::max<int64_t>(ms, 0) / 1000;
    return s < 60 ? std::to_string(s) + " s" : std::to_string(s / 60) + " min " + std::to_string(s % 60) + " s";
}

const char *stepGlyph(const history::Step &s) {
    if (!s.refused.empty()) return "block";
    if (s.act == "click") return "ads_click";
    if (s.act == "type" || s.act == "key") return "keyboard";
    if (s.act == "scroll" || s.act == "can_scroll") return "swipe_vertical";
    if (s.act == "find") return "search";
    if (s.act == "hover") return "arrow_selector_tool";
    if (s.act == "ask") return "help";
    if (s.act == "hand") return "front_hand";
    if (s.act == "reply") return "person";
    if (s.act == "windows" || s.act == "switch") return "select_window";
    if (s.act == "launch") return "open_in_new";
    if (s.act == "close") return "close";
    if (s.act == "wait") return "hourglass_top";
    if (s.act == "picture") return "image";
    return "visibility";
}

// A refusal was told to the agent, about the person.
std::string toYou(std::string s) {
    for (const auto &[was, is] : {std::pair{"the person has", "you have"}, {"the person is", "you are"}, {"the person", "you"}})
        for (size_t at; (at = s.find(was)) != std::string::npos;) s.replace(at, std::string_view(was).size(), is);
    return s;
}

struct Outcome {
    const char *icon, *words;
};
Outcome outcomeOf(const history::Task &t) {
    if (t.running) return {"pending", "Going on"};
    if (t.how == "done") return {"check_circle", "Done"};
    if (t.how == "person") return {"front_hand", "Needed you"};
    if (t.how == "no") return {"help", "Didn't get there"};
    return {"cancel", t.how == "stopped" && !t.ready ? "Didn't start" : t.how == "stopped" ? "Stopped" : "Ended in the middle"};
}

// The app's name; before it was let into one, its id.
std::string appOf(const history::Task &t) { return t.app.empty() ? "Chrome in a sandbox" : t.name.empty() ? t.app : t.name; }

}  // namespace

// One thing at a time, on a thread: the keyring may ask for its password, a model takes a while.
void App::agentRun(const std::string &what, std::string key) {
    if (agent_.busy) return;
    auto job = std::make_shared<AgentState::Job>();
    job->what = what;
    agent_.busy = true, agent_.what = what, agent_.job = job;
    const std::string url = am::load().url;
    std::thread([job, url, key = std::move(key), wake = pickerFd_]() mutable {
        std::string said;
        int rc = 0;
        if (job->what == "check") rc = ask({"--check"}, "", said);
        else {
            if (job->what == "save" && !key.empty()) rc = ask({"--key", "set", url}, key + "\n", said);
            else if (job->what == "forget") rc = ask({"--key", "forget", url}, "", said);
            std::fill(key.begin(), key.end(), '\0');
            std::string no;
            job->hasKey = ask({"--key", "has", url}, "", no) == 0;
        }
        job->rc = rc, job->said = said;
        job->done = true;
        const uint64_t one = 1;
        (void)!::write(wake, &one, sizeof one);
    }).detach();
    dirty_ = true;
}

void App::agentDone() {
    if (!agent_.job || !agent_.job->done) return;
    const auto j = std::exchange(agent_.job, nullptr);
    agent_.busy = false;
    if (j->what != "check") agent_.hasKey = j->hasKey;
    agent_.ok = j->rc == 0;
    agent_.note = j->what == "check" ? (j->said.empty() ? "It ended without an answer." : j->said)
                  : j->rc != 0        ? (j->said.empty() ? "It could not be kept." : j->said)
                  : j->what == "save" ? "Saved."
                                      : "";
    dirty_ = true;
}

void App::agentShown() {
    std::string shut;
    const am::Config c = am::load(&shut);
    agent_.cfg = c, agent_.note = shut, agent_.ok = false, agent_.edited = false;
    agent_.draft = c.activeProfile < 0 && c.url.empty();
    const std::string name = (!agent_.draft && c.activeProfile >= 0 && c.activeProfile < int(c.profiles.size())) ? c.profiles[size_t(c.activeProfile)].name : std::string();
    agentName_.set(name, monoMs()), agentUrl_.set(c.url, monoMs()), agentModel_.set(c.model, monoMs()), agentKey_.clear(monoMs());
    agent_.claude.clear();
    agent_.open = {}, agent_.read.clear(), agent_.all = agent_.clear = false, agent_.stamp.clear();
    history::prune();  // also when the agent isn't used any more
    agentPastRefresh();
    for (const auto &a : DiskCleanup::detectAgents())
        if (a.id == "claude") agent_.claude = a.path;
    if (am::Server s; am::readUrl(c.url, s).empty()) agentRun("has");
    else agent_.hasKey = false;
}

void App::agentSave() {
    if (readOnly_) return notify({Notice::Info, "Read-only mode: nothing was saved."});
    am::Config c = agent_.cfg;
    const auto trim = [](std::string s) {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s.erase(0, std::min(s.find_first_not_of(' '), s.size()));
    };
    am::Profile p;
    p.url = trim(agentUrl_.text), p.model = trim(agentModel_.text), p.pictures = c.pictures;
    am::Server server;
    agent_.ok = false, agent_.note = am::readUrl(p.url, server);
    if (agent_.note.empty() && !am::modelName(p.model)) agent_.note = "Enter the model's name, as the server calls it.";
    if (!agent_.note.empty()) return;
    p.name = am::cleanName(agentName_.text);
    if (p.name.empty()) p.name = am::defaultName(p);
    if (!agent_.draft && c.activeProfile >= 0 && c.activeProfile < int(c.profiles.size())) {
        c.profiles[size_t(c.activeProfile)] = p;
    } else if (c.profiles.size() < size_t(am::kMaxProfiles)) {
        c.profiles.push_back(p);
        c.activeProfile = int(c.profiles.size()) - 1;
        agent_.draft = false;
    } else {
        return void(agent_.note = "Too many profiles (limit is 16).");
    }
    am::syncActive(c);
    if (std::string why; !am::save(c, why)) return void(agent_.note = why + ".");
    agent_.cfg = c, agent_.edited = false;
    agentName_.set(p.name, monoMs()), agentUrl_.set(p.url, monoMs()), agentModel_.set(p.model, monoMs());
    agentRun("save", trim(agentKey_.text));
    std::fill(agentKey_.text.begin(), agentKey_.text.end(), '\0');
    agentKey_.clear(monoMs());
    focus(0);
}

bool App::agentEvent(const Event &e) {
    std::string tail;
    if (!e.under("agent/", &tail)) return false;
    if (e.under("agent/provider/", &tail) || tail == "pictures" || tail == "pictures/sw" || tail == "background" || tail == "background/sw" || tail == "history" || tail == "history/sw") {
        if (readOnly_) return true;
        am::Config c = agent_.cfg;
        if (tail == "claude" || tail == "openai") c.provider = tail;
        else if (tail.rfind("history", 0) == 0) c.history = !c.history;
        else if (tail.rfind("background", 0) == 0) c.background = !c.background;
        else {
            c.pictures = !c.pictures;
            if (!agent_.draft && c.activeProfile >= 0 && c.activeProfile < int(c.profiles.size()))
                c.profiles[size_t(c.activeProfile)].pictures = c.pictures;
        }
        if (std::string why; am::save(c, why)) agent_.cfg = c, agent_.note.clear();
        else notify({Notice::Error, why});
    } else if (tail == "profile/add") {
        if (!agent_.busy) {
            agent_.draft = true, agent_.edited = false, agent_.hasKey = false, agent_.note.clear();
            agentName_.clear(monoMs()), agentUrl_.clear(monoMs()), agentModel_.clear(monoMs()), agentKey_.clear(monoMs());
            focus(26);
        }
    } else if (tail == "profile/delete") {
        if (!readOnly_ && !agent_.busy && !agent_.draft && agent_.cfg.activeProfile >= 0 && agent_.cfg.activeProfile < int(agent_.cfg.profiles.size())) {
            am::Config c = agent_.cfg;
            c.profiles.erase(c.profiles.begin() + c.activeProfile);
            if (c.profiles.empty()) {
                c.activeProfile = -1, c.url.clear(), c.model.clear(), agent_.draft = true;
            } else {
                c.activeProfile = std::min(c.activeProfile, int(c.profiles.size()) - 1);
                am::syncActive(c);
                agent_.draft = false;
            }
            if (std::string why; am::save(c, why)) {
                agent_.cfg = c, agent_.edited = false, agent_.note.clear();
                const std::string name = c.activeProfile >= 0 ? c.profiles[size_t(c.activeProfile)].name : std::string();
                agentName_.set(name, monoMs()), agentUrl_.set(c.url, monoMs()), agentModel_.set(c.model, monoMs()), agentKey_.clear(monoMs());
                if (am::Server s; am::readUrl(c.url, s).empty()) agentRun("has");
                else agent_.hasKey = false;
            } else {
                notify({Notice::Error, why});
            }
            focus(0);
        }
    } else if (e.under("agent/profile/", &tail)) {
        const int idx = std::atoi(tail.c_str());
        if (!readOnly_ && !agent_.busy && idx >= 0 && idx < int(agent_.cfg.profiles.size())) {
            am::Config c = agent_.cfg;
            c.activeProfile = idx;
            am::syncActive(c);
            if (std::string why; am::save(c, why)) {
                agent_.cfg = c, agent_.draft = false, agent_.edited = false, agent_.note.clear();
                agentName_.set(c.profiles[size_t(idx)].name, monoMs()), agentUrl_.set(c.url, monoMs()), agentModel_.set(c.model, monoMs()), agentKey_.clear(monoMs());
                if (am::Server s; am::readUrl(c.url, s).empty()) agentRun("has");
                else agent_.hasKey = false;
            } else {
                notify({Notice::Error, why});
            }
            focus(0);
        }
    } else if (tail == "name") focus(26);
    else if (tail == "url") focus(20);
    else if (tail == "model") focus(21);
    else if (tail == "key") focus(22);
    else if (tail == "save") { if (!agent_.busy) agentSave(); }
    else if (tail == "forget") agentRun("forget");
    else if (tail == "check") agent_.note.clear(), agentRun("check");
    else if (e.under("agent/past/", &tail)) {
        const bool close = agent_.open.file == tail;
        agent_.open = {}, agent_.read.clear();
        if (!close) history::load(tail, agent_.open, true);
    } else if (e.under("agent/read/", &tail)) {
        const size_t i = size_t(std::atoi(tail.c_str()));
        if (!agent_.read.erase(i)) agent_.read.insert(i);
    } else if (e.under("agent/delete/", &tail)) {
        if (!readOnly_ && !history::forget(tail)) notify({Notice::Error, "Could not delete it"});
        agent_.open = {};
        agentPastRefresh();
    } else if (tail == "all") agent_.all = !agent_.all;
    else if (tail == "clear") {
        if (!readOnly_ && std::exchange(agent_.clear, !agent_.clear)) {
            // (One that is still going on goes on being written, to nowhere.)
            for (const std::string &f : history::names()) history::forget(f);
            agent_.open = {};
            agentPastRefresh();
        }
    }
    if (tail != "clear") agent_.clear = false;
    dirty_ = true;
    return true;
}

void App::agentPastRefresh() {
    std::string stamp;
    const auto files = history::names(&stamp);
    const bool going = std::any_of(agent_.past.begin(), agent_.past.end(), [](const auto &t) { return t.running; });  // (it may have died)
    if (stamp == agent_.stamp && !going) return;
    agent_.stamp = stamp;
    agent_.past.clear();
    for (const std::string &f : files)
        if (history::Task t; history::load(f, t, false)) agent_.past.push_back(std::move(t));
    if (!agent_.open.file.empty()) {
        const std::string open = agent_.open.file;
        if (!history::load(open, agent_.open, true)) agent_.open = {};
    }
    dirty_ = true;
}

void App::agentHistory(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &past = agent_.past;
    const float top = y;
    const PillSpec clear{.text = agent_.clear ? "Delete all of it?" : "Clear", .icon = "delete", .variant = agent_.clear ? PillVariant::Filled : PillVariant::Text, .destructive = agent_.clear, .compact = true, .enabled = !readOnly_};
    const float cw = past.empty() ? 0.f : pillWidth(ui_, clear);
    section("agent_history", "History", x, y, w - cw - 16.f);
    if (cw > 0) pillButton(ui_, "agent/clear", x + w - cw, top - 2.f, clear);
    card({x, y, w, 64.f});
    const Box slot = listRow(ui_, "agent/history", {x + 4.f, y + 4.f, w - 8.f, 56.f},
                             {.icon = "history", .text = "Keep a history", .supportingText = "What it read and did, for 30 days, on this computer only", .zoomHover = true, .trailingWidth = kSwitchW});
    toggleSwitch(ui_, "agent/history/sw", slot.x, slot.cy() - kSwitchH / 2.f, agent_.cfg.history, !readOnly_, false);
    y += 64.f + 12.f;
    if (past.empty()) {
        label(ui_, agent_.cfg.history ? "Nothing yet. What the agent does from now on is listed here." : "Nothing is kept.", {x + 4.f, y, w - 8.f, 24.f}, type::bodyMedium, P.colorOnSurfaceVariant);
        y += 36.f;
        return;
    }

    const float left = x + 56.f, width = w - 72.f;
    const auto words = [&](const std::string &s, float at, float room, int most, kit::Font f, stillwater::ui::Rgba ink, float line) {
        y = lines(ui_, wrap(ui_, s, f, room, most), at, y + line * .72f, line, f, ink) + line * .28f;
    };
    // (The card's height is known once its rows are laid out: the frame before's.)
    const float from = y;
    card({x, y, w, std::max(agent_.cardH, 64.f)});
    const size_t shown = agent_.all ? past.size() : std::min<size_t>(past.size(), 6);
    for (size_t i = 0; i < shown; ++i) {
        const history::Task &t = past[i];
        if (i) fill(ui_, {x + 16.f, y, w - 32.f, 1.f}, 0, fade(P.outlineVariant, .6f));
        const Outcome out = outcomeOf(t);
        const bool open = agent_.open.file == t.file;
        const std::string id = "agent/past/" + t.file, sub = " \u00b7 ";
        listRow(ui_, id, {x + 4.f, y + 4.f, w - 8.f, 56.f},
                {.icon = out.icon, .text = t.task.empty() ? "A task whose record is damaged" : t.task, .supportingText = out.words + sub + appOf(t) + sub + clockText(t.at) + sub + std::to_string(t.acts) + (t.acts == 1 ? " step" : " steps"), .trailingIcon = open ? "expand_less" : "expand_more"});
        ui_.tip(id, open ? "Show less" : "Show what it read and did");
        y += 64.f;
        if (!open) continue;

        const history::Task &o = agent_.open;
        if (!o.answer.empty()) words(o.answer, left, width, 12, type::bodyMedium, P.colorOnSurface, 20.f), y += 4.f;
        if (!o.evidence.empty())
            words((o.found ? "On the page: \u201c" : "It says this was on the page, but it isn't in what it read: \u201c") + o.evidence + "\u201d", left, width, 4, type::bodySmall, o.found ? P.colorOnSurfaceVariant : P.errorColor, 17.f), y += 4.f;
        const auto fact = [&](const std::string &name, const std::string &value) {
            label(ui_, name, {left, y, 120.f, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
            label(ui_, value, {left + 120.f, y, width - 120.f, 20.f}, type::bodySmall, P.colorOnSurface);
            y += 22.f;
        };
        y += 4.f;
        if (wrap(ui_, o.task, type::bodyLarge, w - 120.f, 2).size() > 1) words("Task: " + o.task, left, width, 6, type::bodySmall, P.colorOnSurface, 17.f), y += 4.f;
        fact("Used", appOf(o) + (o.app.empty() || o.name.empty() ? "" : " (" + o.app + ")"));
        if (!o.start.empty()) fact("Began at", o.start);
        fact("Decided by", o.model);
        if (o.ready) fact("It was shown", o.pictures ? "Text and pictures" : "Text only");
        if (o.end) fact("Took", tookText(o.end - o.at));
        y += 8.f;

        std::string title;
        for (size_t k = 0; k < o.steps.size(); ++k) {
            const history::Step &s = o.steps[k];
            const float in = left + 28.f, room = width - 28.f;
            const bool no = !s.refused.empty();
            glyph(ui_, stepGlyph(s), left + 9.f, y + 10.f, 18.f, no ? P.errorColor : P.primary);
            words(history::said(s), in, room, 3, type::bodyMedium, P.colorOnSurface, 20.f);
            if (!s.note.empty()) words("Why: " + s.note, in, room, 3, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (no) words("Not done: " + toYou(s.refused), in, room, 3, type::bodySmall, P.errorColor, 17.f);
            if (s.act == "ask") words(s.came.empty() ? "You gave no answer" : "You answered: \u201c" + s.came + "\u201d", in, room, 6, type::bodySmall, P.colorOnSurface, 17.f);
            if (s.came == "it ended here") words("It ended here", in, room, 1, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (!s.asked.empty() && !no) words("You were asked, and allowed it", in, room, 1, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (!s.title.empty() && s.title != title) words("Page: " + (title = s.title), in, room, 2, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (s.secret) words("The page asks for a password or a card: what was on it isn't kept", in, room, 2, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (s.picture) words("It was given a picture, which isn't kept", in, room, 1, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
            if (!s.read.empty()) {
                const bool all = agent_.read.count(k);
                const std::string n = std::to_string(s.read.size());
                const PillSpec more{.text = (k ? n + (s.read.size() == 1 ? " new thing read" : " new things read") : n + (s.read.size() == 1 ? " thing read" : " things read")), .icon = all ? "expand_less" : "expand_more", .variant = PillVariant::Text, .compact = true};
                pillButton(ui_, "agent/read/" + std::to_string(k), in - 12.f, y, more);
                y += pillHeight(more);
                if (all)
                    for (const std::string &r : s.read) words(r.empty() ? "(a field, or a button without words)" : r, in + 8.f, room - 8.f, 3, type::bodySmall, r.empty() ? P.colorOnSurfaceVariant : P.colorOnSurface, 17.f);
            }
            y += 10.f;
        }
        const PillSpec del{.text = "Delete", .icon = "delete", .variant = PillVariant::Tonal, .compact = true, .enabled = !readOnly_ && !o.running};
        pillButton(ui_, "agent/delete/" + o.file, left, y, del);
        y += pillHeight(del) + 16.f;
    }
    if (std::abs(agent_.cardH - (y - from)) > .5f) agent_.cardH = y - from, ui_.wake();
    y += 8.f;
    if (past.size() > 6) {
        const PillSpec more{.text = agent_.all ? "Show fewer" : "Show all " + std::to_string(past.size()), .variant = PillVariant::Text, .compact = true};
        pillButton(ui_, "agent/all", x, y, more);
        y += pillHeight(more) + 8.f;
    }
    y += 8.f;
}

void App::agentPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const am::Config &c = agent_.cfg;
    const bool server = c.provider == "openai";
    const float ix = x + 16.f, iw = w - 32.f;
    const auto paragraph = [&](const std::string &words) {
        y = lines(ui_, wrap(ui_, words, type::bodyMedium, w - 8.f, 6), x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;
    };

    section("agent", "Agent", x, y, w);
    paragraph("The agent does a task for you in an app you choose. Type \"agent\" in the command palette, choose the app and say what it should do. It asks you before it goes into another app or window, and sees nothing else.");

    section("agent_model", "Model", x, y, w);
    // The note first: how high the card is depends on it.
    std::string note = agent_.busy ? (agent_.what == "check" ? "Asking it two small questions\u2026" : agent_.what == "has" ? "" : "One moment\u2026") : agent_.note;
    stillwater::ui::Rgba ink = agent_.busy ? P.colorOnSurfaceVariant : agent_.ok ? P.primary : P.errorColor;
    if (note.empty() && server && agent_.edited) note = "Not saved yet.", ink = P.colorOnSurfaceVariant;
    const auto noteLines = wrap(ui_, note, type::bodySmall, iw, 4);
    const float noteH = note.empty() ? 0.f : float(noteLines.size()) * 17.f + 8.f;
    // Measure wrapped profile pills so the card height is exact.
    struct ProfPill {
        std::string id;
        PillSpec spec;
        float x = 0, y = 0, w = 0;
    };
    std::vector<ProfPill> pills;
    float profH = 0.f;
    if (server) {
        const auto addPill = [&](std::string id, PillSpec spec) {
            const float pw = pillWidth(ui_, spec);
            pills.push_back({std::move(id), std::move(spec), 0.f, 0.f, pw});
        };
        for (size_t i = 0; i < c.profiles.size(); ++i) {
            const bool active = !agent_.draft && c.activeProfile == int(i);
            const std::string labelText = c.profiles[i].name.empty() ? am::defaultName(c.profiles[i]) : c.profiles[i].name;
            addPill("agent/profile/" + std::to_string(i), {.text = labelText, .variant = active ? PillVariant::Filled : PillVariant::Tonal, .compact = true, .enabled = !agent_.busy});
        }
        if (c.profiles.size() < size_t(am::kMaxProfiles))
            addPill("agent/profile/add", {.text = agent_.draft ? "New" : "Add", .icon = "add", .variant = agent_.draft ? PillVariant::Filled : PillVariant::Outlined, .compact = true, .enabled = !agent_.busy});
        float px = 0.f, py = 0.f, rh = 0.f;
        for (ProfPill &pp : pills) {
            if (px > 0.f && px + pp.w > iw) px = 0.f, py += rh + 6.f, rh = 0.f;
            pp.x = px, pp.y = py;
            px += pp.w + 8.f;
            rh = std::max(rh, pillHeight(pp.spec));
        }
        profH = pills.empty() ? 0.f : 18.f + 4.f + py + rh + 12.f;
    }
    const float fields = server ? 4.f * 62.f + 112.f : 28.f + 112.f;
    card({x, y, w, 14.f + 36.f + 14.f + profH + fields + 40.f + 12.f + noteH + 4.f});
    float at = y + 14.f;
    segmented(ui_, "agent/provider", ix, at, providers(), c.provider, true);
    at += 36.f + 14.f;
    bool ready = true;
    if (!server) {
        ready = !agent_.claude.empty();
        label(ui_, elided(ui_, ready ? "Haiku, by the claude command (" + agent_.claude + ") and its sign-in" : "The claude command isn't installed.", type::bodyMedium, iw), {ix, at - 4.f, iw, 24.f},
              type::bodyMedium, ready ? P.colorOnSurfaceVariant : P.errorColor);
        at += 28.f;
    } else {
        if (!pills.empty()) {
            label(ui_, "Profiles", {ix, at, iw, 18.f}, type::labelMedium, P.colorOnSurfaceVariant);
            for (const ProfPill &pp : pills) pillButton(ui_, pp.id, ix + pp.x, at + 22.f + pp.y, pp.spec);
        }
        at += profH;
        const auto field = [&](const char *id, const char *name, Box &box, LineEdit &edit, int f, const std::string &hint, bool secret, float room) {
            label(ui_, name, {ix, at, iw, 18.f}, type::labelMedium, P.colorOnSurfaceVariant);
            box = {ix, at + 19.f, iw - room, 38.f};
            auto shown = edit;
            if (focus_ == f && !secret && !preedit_.empty()) shown.text.insert(shown.cursor, preedit_);
            textField(ui_, id, box, shown, {.placeholder = hint, .password = secret, .focused = focus_ == f});
            if (focus_ == f && !secret) preedit(box, edit, false);
            at += 62.f;
        };
        field("agent/name", "Profile name", agentNameBox_, agentName_, 26, "Cloud, Local, ...", false, 0.f);
        field("agent/url", "Server address", agentUrlBox_, agentUrl_, 20, "https://api.openai.com/v1", false, 0.f);
        field("agent/model", "Model", agentModelBox_, agentModel_, 21, "Its name, as the server calls it", false, 0.f);
        const PillSpec forget{.text = "Forget", .variant = PillVariant::Outlined, .compact = true, .enabled = !agent_.busy};
        const float fw = agent_.hasKey ? pillWidth(ui_, forget) + 10.f : 0.f;
        field("agent/key", "Key", agentKeyBox_, agentKey_, 22, agent_.hasKey ? "Kept encrypted, for this server only" : "None. A server on this computer usually wants none", true, fw);
        if (agent_.hasKey) pillButton(ui_, "agent/forget", x + w - 16.f - fw + 10.f, agentKeyBox_.cy() - pillHeight(forget) / 2.f, forget);
        const auto &now = agent_.cfg;
        const std::string savedName = (!agent_.draft && now.activeProfile >= 0 && now.activeProfile < int(now.profiles.size())) ? now.profiles[size_t(now.activeProfile)].name : std::string();
        agent_.edited = agent_.draft ? (!agentUrl_.text.empty() || !agentModel_.text.empty() || !agentKey_.text.empty())
                                     : (agentName_.text != savedName || agentUrl_.text != now.url || agentModel_.text != now.model || !agentKey_.text.empty());
        ready = !agent_.draft && !agent_.edited && !c.url.empty();
    }
    const Box slot = listRow(ui_, "agent/pictures", {x + 4.f, at - 2.f, w - 8.f, 52.f},
                             {.icon = "image", .text = "It can see pictures", .supportingText = server ? "It finds buttons without words by them. Off for a model without vision" : "It finds buttons without words by them. Off: it gets by on text", .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick});
    toggleSwitch(ui_, "agent/pictures/sw", slot.x, slot.cy() - kSwitchH / 2.f, c.pictures, true, false);
    at += 56.f;
    const Box bgSlot = listRow(ui_, "agent/background", {x + 4.f, at - 2.f, w - 8.f, 52.f},
                               {.icon = "layers", .text = "Run in the background", .supportingText = "Stay on your workspace while it works on its own (Super+= to peek)", .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick});
    toggleSwitch(ui_, "agent/background/sw", bgSlot.x, bgSlot.cy() - kSwitchH / 2.f, c.background, true, false);
    at += 56.f;
    float bx = ix;
    if (server) {
        const PillSpec save{.text = "Save", .variant = PillVariant::Filled, .zoomHover = true, .enabled = agent_.edited && !agent_.busy};
        pillButton(ui_, "agent/save", bx, at + 2.f, save);
        bx += pillWidth(ui_, save) + 10.f;
    }
    pillButton(ui_, "agent/check", bx, at + 2.f, {.text = "Try it", .icon = "bolt", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = ready && !agent_.busy});
    if (server && !agent_.draft && c.activeProfile >= 0 && c.activeProfile < int(c.profiles.size())) {
        const PillSpec del{.text = "Delete", .icon = "delete", .variant = PillVariant::Text, .destructive = true, .zoomHover = true, .enabled = !agent_.busy && !readOnly_};
        pillButton(ui_, "agent/profile/delete", x + w - 16.f - pillWidth(ui_, del), at + 2.f, del);
    }
    at += 48.f;
    if (!note.empty()) lines(ui_, noteLines, ix, at + 12.f, 17.f, type::bodySmall, ink);
    y += 14.f + 36.f + 14.f + profH + fields + 40.f + 12.f + noteH + 4.f + 12.f;

    am::Server s;
    const bool known = am::readUrl(c.url, s).empty();
    paragraph(!server      ? "What the agent reads in its window goes to Anthropic: text, and pictures if it can see them. Haiku is quick and enough for this."
              : !known     ? "What the agent reads in its window goes to the server you enter: text, and pictures if it can see them."
              : s.here     ? "What the agent reads in its window stays on this computer."
                           : "What the agent reads in its window goes to " + s.host + ": text, and pictures if it can see them.");
    agentHistory(x, y, w);
}

}  // namespace settings
