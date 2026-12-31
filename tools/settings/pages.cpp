#include "pages.hpp"
#include "util/i18n.hpp"
#include "util/utf8.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
namespace settings {
namespace {
std::vector<Group> &mutableGroups() {
    static std::vector<Group> table = {
    // One area for how everything looks: the theme, the desktop and its bar, windows, the cursor.
    {"appearance", "Appearance", "palette", {
        {"appearance", "Theme", "palette", "Light or dark, accent color, wallpaper and colors", true, {
            {"appearance", "Light & dark", "dark light theme mode color scheme accent variant gradient appearance match wallpaper hue"},
            {"wallpaper", "Wallpaper", "background image picture desktop wallpaper coastline generator"},
            {"style", "Style", "style styles look buttons switches ripple hover effect mouseover press animation curves adwaita gnome glass frost glow quiet flat corners controls"},
            {"color", "Colors", "color colour palette theme edit customize hex hue saturation brightness vivid preview surface role dark light color"}}},
        // "tray" was a page of its own: its links land on the Tray icons section here.
        {"desktop", "Desktop", "desktop_windows", "Bar, tray, window arrangement, icons and on-screen display", true, {
            {"dock", "Bar", "bar dock plugin tidebar mac-like style layout sidebar top bar bottom bar islands edge left right breadth width app icon size bigger icons installed style panel dock"},
            {"shortcuts", "Bar shortcuts", "bar shortcuts quick actions pin unpin more button control centre center tile plugin scratchpad clipboard screenshot settings notifications overview power accounts shortcuts"},
            {"statusicons", "Status icons", "status icons bar sound network wi-fi bluetooth battery tailscale display warm light always when needed hidden hide show control menu quick settings"},
            {"tray", "Tray icons", "tray system tray status notifier icon hide show bar notification area history forget"},
            {"arrangement", "Window arrangement", "window arrangement full ui mode floating windows float overlap stack stacked free move resize tiling tiles tiled workspace strip experimental experiment"},
            {"desktop", "Icons & shelf", "desktop icons files widgets shelf background opacity transparency hide show desktop"},
            {"osd", "On-screen display", "osd volume brightness backlight keys keyboard popup overlay position align key size offset steps on-screen display"}}},
        {"windows", "Windows", "web_asset", "Corners, shadows, glass and app rules", true, {
            {"windows", "Corners & shadows", "corner radius rounded shadow height elevation popout ambient occlusion window windows"},
            {"buttons", "Window buttons", "window buttons close minimize maximize left right side position order titlebar title bar controls traffic lights gnome kde button-layout"},
            {"bloom", "Edge bloom", "edge bloom glow rim reflection back light transmit strength size tail light dark"},
            {"blur", "Blur & glass", "blur frosted glass backdrop radius passes tone droplet islands sheet lens bend rgb split surface transparency translucent opacity shelf title bar card dock top bar popouts"},
            {"apps", "Per-app rules", "app application per-app window opacity transparency translucent transparent edge cover app blur whitelist rule windows"}}},
        {"cursor", "Cursor", "arrow_selector_tool", "Cursor theme and pointer size", true, {
            {"cursor", "Size", "cursor pointer size px arrow scale big small"},
            {"cursor_theme", "Theme", "cursor theme style xcursor icon system themes"}}}}},
    // The machine itself, as Windows has it: the monitors, power, sound, notifications.
    // The Power and Cooling plugin pages join here (their "power" group is an alias).
    {"system", "System", "computer", {
        {"display", "Display", "monitor", "Scale, color and brightness", true, {
            {"display", "Display", "scale scaling dpi zoom fractional size hidpi color night light warm temperature blue contrast gamma saturation grayscale greyscale vivid invert negative paper grain display virtual screen monitor headless stream unplug windows per workspace limit tiling how many preview layout refresh rate variable vrr freesync g-sync adaptive sync hertz games"},
            {"rotation", "Rotation", "rotation rotate auto-rotate automatic orientation portrait landscape turn screen tablet accelerometer sensor sideways upside down wrong"},
            {"backlight", "Brightness", "brightness backlight adaptive automatic auto content dark boost boosted normal level glare dim shroud shade opacity fade transition delay curve gamma test flicker backlight"}}, -10},
        {"accessibility", "Accessibility", "accessibility_new", "Seeing, listening, keyboard and mouse", true, {
            {"accessibility", "Seeing", "accessibility a11y accessible blind low vision screen reader read aloud voice zoom magnify larger bigger text size scale cursor contrast dark"},
            {"a11y_speech", "Listening and speaking", "accessibility read window aloud text to speech dictation dictate voice typing microphone"},
            {"a11y_keyboard", "Keyboard", "accessibility sticky keys one-handed caps lock tab focus keyboard navigation without mouse"},
            {"a11y_pointer", "Mouse & touchpad", "accessibility mouse pointer speed click double press window buttons side"}}, 5},
        {"battery", "Battery", "battery_full", "Usage per app and runtime", true, {
            {"battery", "Battery", "battery energy power usage drain runtime remaining time left charge limit capacity battery"},
            {"usage", "Where it goes", "usage drain consumption watts split screen devices tracking monitor per-app scaphandre rapl"},
            {"history", "History", "history graph chart drain over time hours days"},
            {"apps", "Apps", "app apps per-app usage energy watt-hours processes cpu gpu since unplugged"},
            {"estimate", "Estimate", "estimate model calibrate calibration learn manual regulator panel backlight baseline fit"}}, 100},
        {"disk_cleanup", "Disk cleanup", "cleaning_services", "Scan for reclaimable space with AI CLIs", true, {
            {"disk_cleanup", "Disk cleanup", "disk cleanup storage free space reclaim cache dnf flatpak logs agy claude codex"},
            {"cleanup_agent", "CLI agent", "agent cli agy claude codex custom command"},
            {"cleanup_findings", "Findings", "findings categories clean terminal report"}}, 10},
        {"sound", "Sound", "volume_up", "Volume, devices, audio focus and notification sounds", true, {
            {"sound", "Volume & devices", "volume speaker output microphone input device sink source pipewire pulse mute sound"},
            {"sound_windows", "Sound follows windows", "spatial sound follows windows position left right stereo pan side speakers headphones earphones hdmi displayport room strength workspace height up down vertical muffle minimized engine plugin media app left out"},
            {"audio_focus", "Audio focus", "audio focus media player mpris pause cooldown music"},
            {"notification_sounds", "Notification & system sounds", "notification sounds chime tone beep volume feedback event login message-new-instant bell complete theme ocean sound"},
            {"app_volumes", "App volumes", "app application volume stream mixer per-app mute"}}, 10},
        {"notifications", "Notifications", "notifications", "Pop-ups, do not disturb and per-app rules", true, {
            {"notifications", "Notifications", "notification banner popup pop-up toast card do not disturb dnd quiet silence focus sound chime tone timeout duration urgent critical stack test notifications"},
            {"notification_apps", "Apps", "app apps per-app notification popup pop-up popout widget silence mute direct history forget"}}, 10},
        {"timers", "Setting timers", "timer", "Temporary changes", false, {{"timers", "Setting timers", "timer temporary transient until for while schedule setting timers"}}, 10},
        {"time", "Date & Time", "schedule", "Time format, time zone and automatic sync", true, {
            {"time_format", "Time format", "time format 12 24 hour clock am pm morning evening"},
            {"ntp", "Network time", "ntp automatic time sync network clock server"},
            {"timezone", "Time zone", "timezone time zone region city country utc offset dst"}}, 10},
        {"language", "Language & Region", "translate", "Display language, regional format and language packs", true, {
            {"display_language", "Display Language", "language locale translate ui catalog plural rtl ltr default english pack"},
            {"packs", "Language Packs", "language packs swlang plugins install"},
            {"preview", "Localization Preview", "preview locale direction rtl ltr plural"}}, 10}}},
    {"connections", "Connections", "wifi", {
        {"wifi", "Wi-Fi & network", "wifi", "Networks, wired, VPN and data usage", true, {
            {"wifi", "Wi-Fi", "wifi wi-fi wireless network wlan ssid password connect disconnect forget saved remembered scan signal hotspot captive portal sign in login hotel airport static ip dhcp dns gateway wi-fi"},
            {"wired", "Wired connection", "ethernet wired lan cable adapter usb tethering static ip dhcp dns gateway"},
            {"vpn", "VPN", "vpn tailscale tailnet wireguard openvpn dns"},
            {"data", "Data usage", "network data usage bandwidth download upload traffic internet wifi metered per app bytes megabytes gigabytes speed rate netmon suspend wait transfer data usage"}}},
        {"bluetooth", "Bluetooth", "bluetooth", "Paired and nearby devices", true, {
            {"bluetooth", "Bluetooth", "bluetooth pair pairing unpair forget connect disconnect headphones headset earbuds speaker mouse keyboard controller device nearby discover pin passkey bluetooth"}}},
        {"system_network", "Stillwater network", "hub", "What Stillwater's parts and plugins reach on the internet", true, {
            {"system_network", "Stillwater network", "stillwater network internet connections service broker activity monitor traffic outgoing privacy"},
            {"sn_services", "System services", "maps tiles calendars album covers time zone location turn off block internet endpoint online services telemetry"},
            {"sn_plugins", "Plugins", "plugin plugins internet access websites hosts servers block turn off per plugin"},
            {"sn_connections", "Connections", "connections log history servers hosts refused open now"},
            {"sn_requests", "Requests", "record requests inspect urls live debug developer"},
            {"sn_log", "Log", "log clear forget history kept days"}}}}},
    {"input", "Input", "keyboard", {
        {"pointer", "Mouse & touchpad", "mouse", "Speed, scrolling and the pen", true, {
            {"pointer", "Mouse", "mouse pointer cursor speed sensitivity acceleration accel scroll wheel natural reverse direction mouse"},
            {"touchpad", "Touchpad", "touchpad trackpad pointer speed tap click two finger three finger swipe gesture scroll natural reverse direction workspaces touchpad"},
            {"pen", "Pen", "pen stylus eraser barrel button pressure tilt usi wacom drawing tablet right click"}}},
        // The first section's id is "input": the old "Keyboard & input" page's links land here.
        {"ime", "IME", "spellcheck", "Languages, input sources, autocorrect and dictionary", true, {
            {"input", "Typing & Autocorrect", "ime input method autocorrect typing spelling spell check typo fix correct sentence gestures backspace arrows autoclose brackets quotes parenthesis"},
            {"languages", "Languages & Input", "language languages input sources keyboard layout fcitx5 ibus swlang ime switch"},
            {"suggestions", "Suggested words", "suggested learned words agy antigravity review queue undo repeat suggestions"},
            {"dictionary", "Dictionary", "personal dictionary words add remove search custom vocabulary enchant chrome share gtk apps private spelling list language dictionary"},
            {"vocabulary", "Vocabulary", "medical terms clinical vocabulary word list biomedical vocabulary"}}},
        {"keys", "Keyboard", "keyboard", "Sticky keys, Caps Lock, shortcuts and remapping", true, {
            {"typing", "Typing", "sticky keys sticky modifiers latch one-handed tap shift ctrl alt super hold modifier double tap shift caps lock key reassign remap escape backspace launcher accessibility keyboard game workspace games mode steam proton"},
            {"screen_keyboard", "On-screen keyboard", "on-screen keyboard virtual touch keyboard osk touchscreen tablet typing floating docked edge left handed right automatic open text field password show pressed keys"},
            {"keys", "Shortcuts", "keyboard shortcuts hotkeys key bindings keybinds combination super modifier media keys volume mute play pause next previous lock screen power suspend screenshot launcher overview rotate rotation orientation auto-rotate command run keyboard"},
            {"remap", "Key remapping", "remap remapping swap key function keys f keys top row multimedia media key volume play pause brightness acts as keyboard"},
            {"builtin", "Built-in shortcuts", "built-in default shortcuts super tab launcher app grid close restart reload keyboard"}}},
        {"speech", "Speech", "record_voice_over", "Reading out, and dictation", true, {
            {"speech", "Reading out", "speech screen reader read aloud text to speech tts voice orca speech dispatcher espeak piper accessibility blind low vision rate pitch"},
            {"dictation", "Dictation", "dictation dictate speech to text stt voice typing microphone transcribe whisper model engine"},
            {"agent_speech", "The agent", "agent ai assistant talk ask answer aloud voice listen reply spoken"}}}}},
    {"privacy", "Privacy & security", "security", {
        {"permissions", "App permissions", "shield_person", "Camera, microphone, location and what apps were allowed", true, {
            {"permissions", "App permissions", "app permissions privacy camera webcam blocked unblock allow deny microphone mic location background notifications screenshot wallpaper gamemode realtime remembered screen share remote desktop portal flatpak snapshot forget reset"}}},
        {"capture", "Screen capture", "screen_share", "Screen sharing and programs that may capture", true, {
            {"capture", "Screen sharing", "screen capture share sharing screencast video call zoom meet teams browser tab window monitor picker portal privacy stop sharing"},
            {"capture_tools", "Programs that capture any time", "capture record recording screenshot obs grim wf-recorder tool allow trusted program screen capture"}}},
        {"location", "Location", "location_on", "Positioning and system map provider", true, {
            {"location", "Location services", "location geolocation coarse fine gps gnss position coordinates latitude longitude accuracy"},
            {"coarse", "Coarse positioning", "coarse wifi network ip geoclue approximate location"},
            {"fine", "Fine positioning", "fine gps gnss satellite radio nmea receiver"},
            {"map_provider", "Map service", "map provider openstreetmap carto opentopomap tiles preview"}}},
        {"lock", "Lock screen", "lock", "Look, PIN and fingerprint", true, {
            {"locklook", "Look", "look lock screen theme style clock horizon backlit appearance design change"},
            {"lock", "Lock screen", "lock screen pin code unlock password security sign in passcode digits lock screen"},
            {"fingerprint", "Fingerprint", "fingerprint finger reader sensor fprintd biometric enroll enrol add remove touch swipe unlock fingerprint sudo pam polkit permission prompt password trouble help not allowed busy recognised recognized"}}},
        {"signin", "Login screen", "groups", "Who starts the desktop, and signing in as somebody else", true, {
            {"signin", "How it is now", "login screen signing in sign in people accounts switch user users multiple gdm sddm display manager greeter automatic autologin boot start"},
            {"signin_changes", "What turning it on does", "login screen account stillwater isolated compositor crash"},
            {"signin_do", "Turn it on", "login screen try turn on off undo install setup terminal"}}}}},
    {"accounts", "Apps & accounts", "apps", {
        {"startup", "Startup apps", "rocket_launch", "Apps that start at login", true, {{"startup", "Startup apps", "startup autostart login boot launch preload prelaunch chrome background session startup apps"}}},
        {"options", "Files", "folder", "Selection method", false, {{"options", "Files", "options files selection select click regular toggle multiple items files-neo"}}},
        {"player", "Video player", "smart_display", "Power saving and picture quality", true, {
            {"player", "Video player", "video player mpv movie film youtube music watchlist playback power saving saver quality preset automatic frame rate fps limit 30 scaling scaler bilinear lanczos spline dither dithering fbo format deband tone mapping hdr hardware decoding vaapi software threads buffer cache opengl gpu heat hot battery apply video player"}}},
        {"screen_time", "Screen time", "hourglass_top", "How long each app had the screen", true, {
            {"screen_time", "Screen time", "screen time usage app activity hours daily weekly chart"},
            {"screen_time_apps", "Apps", "app apps per-app screen time runtime opens"},
            {"last_used", "Last used", "last used app recent history"}}},
        {"calendars", "Calendars", "calendar_month", "Subscribed feeds", true, {{"calendars", "Calendars", "calendar ical ics feed google subscribe events agenda calendars"}}},
        {"plugins", "Plugins", "extension", "Installed settings and file manager plugins", true, {{"plugins", "Plugins", "plugin plugins extensions power cooling files-neo gdrive vault security"}}},
        {"sync", "Sync", "sync", "Scratchpad and clipboard across machines", false, {{"sync", "Sync", "sync synchronize firebase google sign in account passphrase encryption encrypted scratchpad clipboard copy paste other machines devices computers windows laptop share cloud notes text offline conflict sync"}}}}},
    {"automation", "Automation", "auto_mode", {
        {"agent", "Agent", "smart_toy", "Which model decides for the agent, and what it did", true, {
            {"agent", "Agent", "automation agent ai assistant web agent browse autonomous"},
            {"agent_model", "Model", "model claude haiku anthropic openai compatible endpoint server address api key ollama openrouter llama vllm local llm vision multimodal"},
            {"agent_history", "History", "agent history log what it did looked at read steps past tasks privacy clear delete"}}},
        {"app_menus", "App menus", "menu_open", "One menu for every app, and which apps are read for it", true, {
            {"app_menus", "App menus", "automation app menu corner top-left pill menu bar global menu mac style command palette this app"},
            {"app_menu_apps", "Apps", "apps per-app automation controls buttons accessibility at-spi atspi dbusmenu electron vs code chrome read full menus only off"}}},
        {"assign_workspaces", "Assign workspaces", "workspaces", "Auto-launch apps into numbered workspaces", true, {
            {"assign_workspaces", "Assign workspaces", "automation assign workspaces numbered fixed workspace auto launch app rule first instance only wine proton exe steam"},
            {"assigned", "Assigned apps", "assigned apps rules workspace 1 2 3 4 5 6 7 8 9 10 first instance"},
            {"reserved_workspaces", "Reserved workspaces", "reserved reserve keep closed only assigned apps block stop spawn open other windows outside numbered workspace"}}}}},
    {"experiments", "Experiments", "science", {
        {"experiments", "Experimental UI", "science", "Unfinished ideas, off by default", true, {
            {"damage", "Damage overlay", "experimental experiment damage tracker tracking overlay redraw repaint flash windows layer camera animation debug render renderer experiments region"},
            {"blurboxes", "Blur boxes", "experimental experiment blur boxes cache region slidebox glass popout widget backdrop live blur overlay debug render renderer experiments"},
            {"blurtrace", "Blur call trace", "experimental experiment blur trace log calls callers timing profile kawase gaussian live glass slidebox debug render renderer experiments"}}}}}
    };
    return table;
}
std::vector<Group> &baseSnapshot() {
    static std::vector<Group> snap = mutableGroups();
    return snap;
}
} // namespace

const std::vector<Group> &groups() {
    return mutableGroups();
}

void clearPluginPages() {
    mutableGroups() = baseSnapshot();
}

void unregisterPluginPage(const std::string &pageId) {
    (void)baseSnapshot();
    for (auto &g : mutableGroups())
        g.pages.erase(std::remove_if(g.pages.begin(), g.pages.end(), [&](const Page &p) { return p.id == pageId; }), g.pages.end());
}

std::string canonicalGroup(const std::string &groupId) {
    // Groups that were merged: plugins may still name them.
    if (groupId == "personalize" || groupId == "desktop") return "appearance";
    if (groupId == "display" || groupId == "power" || groupId == "media") return "system";
    return groupId;
}

void registerPluginPage(const std::string &requested, Page page) {
    (void)baseSnapshot();
    const std::string groupId = canonicalGroup(requested);
    for (auto &g : mutableGroups()) {
        if (g.id != groupId) continue;
        for (const auto &existing : g.pages) {
            if (existing.id == page.id) return;
        }
        g.pages.push_back(std::move(page));
        std::stable_sort(g.pages.begin(), g.pages.end(),
                         [](const Page &a, const Page &b) { return a.order < b.order; });
        return;
    }
}
std::string lower(std::string s) {
    std::u32string u = utf8::decode(s);
    for (char32_t &c : u) c = utf8::lower(c);
    return utf8::encode(u);
}
std::vector<std::string> words(const std::string &s) {
    std::istringstream in(lower(s)); std::vector<std::string> out; std::string w;
    while (in >> w) out.push_back(w);
    return out;
}
bool hasAll(const std::string &hay, const std::vector<std::string> &ws) {
    const auto h = lower(hay);
    return std::all_of(ws.begin(), ws.end(), [&](const auto &w) { return h.find(w) != std::string::npos; });
}
Destination resolve(std::string target) {
    static const Page search{"search", "Search", "search", "Find any setting", false, {{"search", "Search", ""}}};
    const auto hash = target.find('#');
    if (hash != std::string::npos) {
        std::string id = target.substr(0, hash);
        id = id.substr(0, id.find('/'));
        const std::string sec = target.substr(hash + 1);
        const std::string secBase = sec.substr(0, sec.find('/'));
        if (id == "search") return {&search, {}};
        for (const auto &g : groups()) for (const auto &p : g.pages) if (p.id == id) {
            for (const auto &s : p.sections) if (!sec.empty() && s.id == sec) return {&p, sec};
            for (const auto &s : p.sections) if (!secBase.empty() && s.id == secBase) return {&p, secBase};
            return {&p, {}};
        }
        return {};
    }
    const auto lookup = [&](const std::string &id) -> Destination {
        if (id == "search") return {&search, {}};
        for (const auto &g : groups()) for (const auto &p : g.pages) if (p.id == id) return {&p, {}};
        for (const auto &g : groups()) for (const auto &p : g.pages)
            for (size_t i = 0; i < p.sections.size(); ++i)
                if (p.sections[i].id == id) return {&p, i ? id : ""};
        return {};
    };
    if (const auto d = lookup(target)) return d;
    const auto slash = target.find('/');
    return slash == std::string::npos ? Destination{} : lookup(target.substr(0, slash));
}
std::vector<const Page *> filter(const std::string &query) {
    std::vector<const Page *> out; const auto ws = words(query);
    for (const auto &g : groups()) for (const auto &p : g.pages) {
        std::string hay = p.title + " " + p.subtitle + " " + g.title + " " +
                          stillwater::i18n::tr("settings.page." + p.id, "") + " " +
                          stillwater::i18n::tr("settings.group." + g.id, "");
        for (const auto &s : p.sections)
            hay += " " + s.title + " " + s.keywords + " " +
                   stillwater::i18n::tr("settings.section." + p.id + "." + s.id, "");
        if (hasAll(hay, ws)) out.push_back(&p);
    }
    return out;
}
std::string sectionFor(const Page &p, const std::string &query) {
    const auto ws = words(query); if (ws.empty()) return {};
    for (size_t i = 1; i < p.sections.size(); ++i) {
        const std::string &sid = p.sections[i].id;
        const std::string hay = p.sections[i].title + " " + p.sections[i].keywords + " " +
                                stillwater::i18n::tr("settings.section." + p.id + "." + sid, "");
        if (hasAll(hay, ws)) return sid;
    }
    return {};
}
}
