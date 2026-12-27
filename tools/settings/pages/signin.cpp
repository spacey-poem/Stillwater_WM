// Privacy & security > Login screen: who starts the desktop. As shipped the login manager signs the person in and the
// compositor runs as them, its interface in a process of its own. Turned on (docs/split-plan.md, sections 15 and 16), GDM or
// SDDM signs in an account that is nobody's, whose compositor shows Stillwater's own login screen to everybody.
// This page changes nothing by itself: it says what will happen and types the command (`stillwater-system-setup display`)
// into the terminal below, where the person reads it and presses Enter.

#include "app.hpp"
#include "fingerprint_pam.hpp"
#include "util/account.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace settings {
using namespace kit;

namespace {

std::string slurp(const std::string &path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string shellQuoted(const std::string &s) {
    std::string out = "'";
    for (char c : s) c == '\'' ? out += "'\\''" : out += c;
    return out + "'";
}

std::string setupTool() {
#ifdef MYSHELL_DEV_OVERRIDES
    if (const char *t = std::getenv("STILLWATER_SETTINGS_SETUP"); t && *t) return t;
#endif
    return systemSetupPath();
}

// Where ./install.sh ran, "" for a release: only a checkout of this person's (or root's) that is still there.
std::string checkout() {
    std::string dir;
    for (const char *p : {"/usr/local/share/stillwater-core/source", "/usr/share/stillwater-core/source"})
        if (dir = slurp(p); !dir.empty()) break;
    dir = dir.substr(0, dir.find('\n'));
    struct stat st {};
    if (dir.empty() || dir[0] != '/' || ::stat((dir + "/system/install.sh").c_str(), &st) != 0) return "";
    return st.st_uid == ::getuid() || st.st_uid == 0 ? dir : "";
}

// This account's interface runs in a process of its own (it calls itself sw-interface).
bool interfaceApart() {
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator("/proc", ec)) {
        const std::string name = e.path().filename();
        if (name.empty() || name[0] < '0' || name[0] > '9') continue;
        struct stat st {};
        if (::stat(e.path().c_str(), &st) == 0 && st.st_uid == ::getuid() && slurp(e.path().string() + "/comm") == "sw-interface\n") return true;
    }
    return false;
}

}  // namespace

void App::signinQuery() {
    signin_ = {};
    signin_.asked = true;
    signin_.apart = interfaceApart();
    signin_.tool = setupTool();
    // An older tool has no `display state`, and would ask for a password.
    if (signin_.tool.empty() || slurp(signin_.tool).find("display_state()") == std::string::npos) return;
    FILE *p = ::popen((shellQuoted(signin_.tool) + " display state 2>/dev/null </dev/null").c_str(), "re");
    if (!p) return;
    char line[2048];
    while (std::fgets(line, sizeof line, p)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == ' ')) l.pop_back();
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        if (k == "manager") signin_.manager = v;
        else if (k == "missing") signin_.known = true, signin_.missing = v;
        else if (k == "running") signin_.running = v;
        else if (k == "boots") signin_.boots = v == "yes";
    }
    ::pclose(p);
}

// A command in the page's terminal ended: it may have changed what the page says.
void App::signinTerminal() {
    if (!page_ || page_->id != "signin" || !term_) return;
    if (term_->busy()) signinStale_ = true;
    else if (signinStale_) signinStale_ = false, signinQuery(), dirty_ = true;
}

void App::signinPage(float x, float &y, float w) {
    if (!signin_.asked) signinQuery();
    if (!lockQueried_) lockQuery();
    const auto &P = ui_.pal();
    const SigninState &s = signin_;
    const std::string manager = s.manager == "gdm" ? "GDM" : s.manager == "sddm" ? "SDDM" : "";
    const std::string them = manager.empty() ? "Your login manager" : manager;
    const bool ready = s.known && s.missing.empty();

    const auto paragraph = [&](const std::string &words) {
        y = lines(ui_, wrap(ui_, words, type::bodyMedium, w - 8.f, 6), x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;
    };
    struct Row {
        std::string id, icon, title, words, button;
        PillVariant variant = PillVariant::Tonal;
        bool enabled = true;
    };
    // Rows as tall as their words need.
    const auto rows = [&](const std::vector<Row> &list) {
        struct Shape { float button, h; std::vector<std::string> words; };
        std::vector<Shape> shapes;
        float total = 8.f;
        for (const Row &r : list) {
            const float bw = r.button.empty() ? 0.f : pillWidth(ui_, {.text = r.button, .variant = r.variant, .compact = true}) + 16.f;
            auto words = wrap(ui_, r.words, type::bodyMedium, w - 56.f - 16.f - bw, 5);
            const float h = 16.f + 22.f + 20.f * float(words.size());
            shapes.push_back({bw, h, std::move(words)});
            total += h;
        }
        card({x, y, w, total});
        y += 4.f;
        for (size_t i = 0; i < list.size(); ++i) {
            const Row &r = list[i];
            const Shape &sh = shapes[i];
            glyph(ui_, r.icon, x + 28.f, y + 8.f + 11.f, 20, P.primary);
            text(ui_, r.title, x + 56.f, midBaseline(ui_, type::bodyLarge, y + 8.f, 22.f), type::bodyLarge, P.colorOnSurface);
            lines(ui_, sh.words, x + 56.f, y + 8.f + 22.f + 14.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant);
            if (!r.button.empty())
                pillButton(ui_, "signin/" + r.id, x + w - sh.button, y + sh.h / 2.f - 16.f,
                           {.text = r.button, .variant = r.variant, .compact = true, .enabled = r.enabled && !readOnly_});
            y += sh.h;
        }
        y += 4.f + 24.f;
    };

    section("signin", "How it is now", x, y, w);
    {
        Row now{"", "person", "Your desktop runs as you",
                them + " signs you in, and everything is started in your account. " +
                    (s.apart ? "The screen and the interface are two programs: if the interface crashes it comes back, and your apps stay open."
                             : "The interface is part of the program that draws the screen.")};
        if (s.running == "boot")
            now = {"", "groups", "Stillwater's own login screen is on", "It started with the computer, in an account of its own. Everybody signs in there, each to their own desktop."};
        else if (s.running == "try")
            now = {"", "science", "Stillwater's login screen is being tried", "It is on another screen of this computer: Ctrl+Alt+F8. Nothing at the start has changed."};
        std::vector<Row> list{now};
        if (s.boots != (s.running == "boot"))
            list.push_back({"", "restart_alt", s.boots ? "On from the next start" : "Off from the next start",
                            s.boots ? them + " will start Stillwater's login screen when you restart." : them + "'s own login screen comes back when you restart."});
        rows(list);
    }

    section("signin_changes", "What turning it on does", x, y, w);
    rows({
        {"", "person_add", "It makes an account called \u201cstillwater\u201d",
         "It only draws the screen and asks who you are. It has no password, so nobody can sign in with it, and it can't read anybody's files."},
        {"", "login", them + " signs that account in when the computer starts",
         "This is a setting of " + (manager.empty() ? std::string("GDM or SDDM") : manager) + "'s own. It stays installed, and its login screen comes up if Stillwater's can't run."},
        {"", "desktop_windows", "You sign in on Stillwater's login screen",
         "With the password you have now. Your desktop, apps and files stay yours, in your account."},
        {"", "swap_horiz", "One person at a time, for now",
         "The next person signs in after you sign out. The keys for screen and keyboard brightness don't work there yet."},
    });

    section("signin_do", "Turn it on", x, y, w);
    paragraph("Each button types a command into the terminal below. Nothing happens until you press Enter there, and it asks for your password.");
    std::vector<Row> steps;
    if (!ready) {
        const bool can = !checkout().empty();
        steps.push_back({"install", "download", "Install the missing parts",
                         can ? "The login screen's service and its helper, from the folder Stillwater was installed from. Nothing is turned on by it."
                             : "Run ./install.sh and system/install.sh userswitch display in the folder you installed Stillwater from.",
                         can ? "Install" : "", PillVariant::Filled});
    }
    if (s.running == "no" || !ready)
        steps.push_back({"try", "science", "Try it first",
                         "Opens it beside your desktop: Ctrl+Alt+F8 goes there, Ctrl+Alt+F2 comes back. You can't be signed in twice, so use another account there.",
                         "Try it", ready && steps.empty() ? PillVariant::Filled : PillVariant::Tonal, ready});
    if (!s.boots)
        steps.push_back({"on", "power_settings_new", "Use it from the next start",
                         manager.empty() && ready ? "Only GDM and SDDM can start it, and this computer has neither."
                                                  : "Your desktop stays as it is until you restart.",
                         "Turn on", PillVariant::Tonal, ready && !manager.empty()});
    if (s.boots || s.running == "try")
        steps.push_back({"off", "undo", s.boots ? "Go back to " + them + "'s login screen" : "End the trial",
                         s.boots ? "Puts its settings back as they were, from the next start. If you can't sign in: Ctrl+Alt+F3, sign in there, and run the same command."
                                 : "Closes it, and whoever is signed in there. Your desktop here isn't touched.",
                         s.boots ? "Turn off" : "End", PillVariant::Outlined, ready});
    rows(steps);

    // The older way (the compositor's account as a login of GDM's, docs/updates.md): only to leave it.
    if (autologin_ == 1 && !s.boots)
        rows({{"old", "history", "An older automatic sign-in is on", "The way from before this page. Turn it off before you use the new one.", "Turn off", PillVariant::Outlined, !s.tool.empty()}});
    if (lockGreeter_)
        rows({{"gdm", "logout", gdmConfirm_ ? "Click again to leave" : "Return to the GDM login screen",
               "Ends this session: everyone's windows close, their sessions stay signed in.", gdmConfirm_ ? "Leave" : "Return", PillVariant::Outlined}});
}

bool App::signinEvent(const Event &e) {
    std::string what;
    if (!e.under("signin/", &what)) return false;
    dirty_ = true;
    if (readOnly_) return true;
    const std::string tool = "sudo " + (signin_.tool.find_first_of(" '\"\\$`") == std::string::npos ? signin_.tool : shellQuoted(signin_.tool));
    if (what == "install") {
        const std::string dir = checkout();
        if (dir.empty()) return true;
        // Without the tool (or with an older one) nobody has said what is missing: the lot.
        const bool core = !signin_.known || signin_.missing.find("/bin/") != std::string::npos || signin_.missing.find("/lib/stillwater/") != std::string::npos;
        openTerminal("cd " + shellQuoted(dir) + " && " + (core ? "./install.sh && " : "") + "system/install.sh userswitch display");
    } else if (what == "try" || what == "on" || what == "off") {
        openTerminal(tool + " display " + what);
    } else if (what == "old") {
        openTerminal(tool + " autologin off");
    } else if (what == "gdm" && lockGreeter_) {
        if (gdmConfirm_) lockReturnToGdm();
        gdmConfirm_ = !gdmConfirm_;
    }
    return true;
}

}  // namespace settings
