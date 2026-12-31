// Automation > Assign workspaces: assign Linux and Wine/Proton apps to numbered
// workspaces (1..10), with an optional "first instance only" toggle per rule.
// Backed by myshell-wm.sock (GET_WORKSPACE_ASSIGNMENTS / SET_WORKSPACE_ASSIGNMENTS)
// and $XDG_CONFIG_HOME/stillwater/workspace_assignments.json. Reserved workspaces (only their
// assigned apps open there): GET/SET_WORKSPACE_RESERVED, workspace_reserved.json.

#include "app.hpp"
#include "pointer_prefs.hpp"
#include "util/config.hpp"
#include "util/icons.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;
using stillwater::util::WorkspaceAssignment;

namespace {

constexpr float kPad = 16.f;

std::string lowerStr(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trimStr(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool endsWithCi(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    return lowerStr(s.substr(s.size() - suffix.size())) == lowerStr(suffix);
}

std::string shortenHome(const std::string &path) {
    const char *home = std::getenv("HOME");
    if (home && *home) {
        const std::string h(home);
        if (path == h) return "~";
        if (path.size() > h.size() && path.rfind(h, 0) == 0 && path[h.size()] == '/') {
            return "~" + path.substr(h.size());
        }
    }
    return path;
}

// Reads Wine/Proton environment hints for a running XWayland/Linux process.
std::string procWineDetail(uint32_t pid, const std::string &appId) {
    if (pid == 0) return {};
    std::ifstream in("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string raw = ss.str();
    std::string prefix, steamId, umuId;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nul = raw.find('\0', pos);
        if (nul == std::string::npos) nul = raw.size();
        const std::string_view kv(raw.data() + pos, nul - pos);
        if (kv.rfind("WINEPREFIX=", 0) == 0) prefix = std::string(kv.substr(11));
        else if (kv.rfind("SteamGameId=", 0) == 0) steamId = std::string(kv.substr(12));
        else if (kv.rfind("UMU_ID=", 0) == 0) umuId = std::string(kv.substr(7));
        pos = nul + 1;
    }
    const bool isWin = endsWithCi(appId, ".exe") || endsWithCi(appId, ".msi") ||
                       lowerStr(appId).rfind("steam_app_", 0) == 0 || !prefix.empty() || !umuId.empty();
    if (!isWin) return {};
    std::string out;
    if (!steamId.empty() && steamId != "0") out = "Steam #" + steamId;
    else if (!umuId.empty()) out = "UMU " + umuId;
    if (!prefix.empty()) {
        if (!out.empty()) out += " · ";
        out += "Prefix " + shortenHome(prefix);
    }
    if (out.empty()) out = "Wine / Proton";
    return out;
}

}  // namespace

// The answer to `cmd`: the line that starts with eventPrefix, without it ("": none came). Also sound.cpp's.
std::string askWmLine(const std::string &cmd, const std::string &eventPrefix, int timeoutMs = 400) {
    const int fd = connectWm();
    if (fd < 0) return {};
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string out;
    if (sendLine(fd, cmd + "\n")) {
        std::string buf;
        char chunk[4096];
        for (int tries = 0; tries < 24; ++tries) {
            const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
            if (n <= 0) break;
            buf.append(chunk, size_t(n));
            if (eventPrefix.empty()) {
                const size_t nl = buf.find('\n');
                if (nl != std::string::npos) {
                    out = buf.substr(0, nl);
                    break;
                }
            } else {
                const size_t at = buf.find(eventPrefix);
                if (at != std::string::npos) {
                    const size_t nl = buf.find('\n', at);
                    if (nl != std::string::npos) {
                        out = buf.substr(at + eventPrefix.size(), nl - at - eventPrefix.size());
                        break;
                    }
                }
            }
        }
    }
    ::close(fd);
    return out;
}

namespace {

std::vector<Segment> numberedWorkspaceSegments(int start, int end) {
    std::vector<Segment> opts;
    for (int i = start; i <= end; ++i) {
        const std::string tip = i == 10 ? "Workspace 10 (Super+0)" : "Workspace " + std::to_string(i) + " (Super+" + std::to_string(i) + ")";
        opts.push_back({std::to_string(i), std::to_string(i), {}, tip});
    }
    return opts;
}

float drawWorkspacePickerRows(Ui &ui, const std::string &idPrefix, float x, float y, float w, uint32_t currentWs) {
    const std::vector<Segment> all = numberedWorkspaceSegments(1, 10);
    const float oneRowW = segmentedWidth(ui, all, 8.f);
    if (oneRowW <= w) {
        segmented(ui, idPrefix, x, y, all, std::to_string(currentWs), true, 8.f);
        return 36.f;
    }
    const std::vector<Segment> row1 = numberedWorkspaceSegments(1, 5);
    const std::vector<Segment> row2 = numberedWorkspaceSegments(6, 10);
    segmented(ui, idPrefix, x, y, row1, currentWs <= 5 ? std::to_string(currentWs) : std::string(), true, 10.f);
    segmented(ui, idPrefix, x, y + 42.f, row2, currentWs >= 6 ? std::to_string(currentWs) : std::string(), true, 10.f);
    return 78.f;
}

float measureWorkspacePickerRows(Ui &ui, float w) {
    const std::vector<Segment> all = numberedWorkspaceSegments(1, 10);
    return segmentedWidth(ui, all, 8.f) <= w ? 36.f : 78.f;
}

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + kPad, y, w - 2.f * kPad, 1.f}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

}  // namespace

void App::refreshWorkspaceAssignments() {
    const std::string reply = askWmLine("GET_WORKSPACE_ASSIGNMENTS", "EVENT:WORKSPACE_ASSIGNMENTS ");
    if (!reply.empty()) {
        bool ok = false;
        auto parsed = stillwater::util::parseWorkspaceAssignmentsJson(reply, &ok);
        if (ok) {
            wsAssignments_ = std::move(parsed);
            wsAssignWmOnline_ = true;
            wsAssignLoaded_ = true;
        }
    }
    if (!wsAssignLoaded_) {
        wsAssignments_ = stillwater::util::loadWorkspaceAssignments(
            stillwater::iface::configPath("workspace_assignments.json"));
        wsAssignWmOnline_ = false;
        wsAssignLoaded_ = true;
    }

    const std::string reserved = askWmLine("GET_WORKSPACE_RESERVED", "EVENT:WORKSPACE_RESERVED ");
    bool reservedOk = false;
    if (!reserved.empty()) wsReserved_ = stillwater::util::parseReservedWorkspacesJson(reserved, &reservedOk);
    if (!reservedOk)
        wsReserved_ = stillwater::util::loadReservedWorkspaces(stillwater::iface::configPath("workspace_reserved.json"));

    refreshRunningWindows();
}

void App::refreshRunningWindows() {
    if (!wsApps_) wsApps_ = std::make_unique<stillwater::svc::Apps>();
    else wsApps_->poll();

    wsRunningWindows_.clear();
    const std::string winJson = askWmLine("GET_WINDOWS", "");
    if (!winJson.empty()) {
        wsAssignWmOnline_ = true;
        const stillwater::json::Value root = stillwater::json::parse(winJson);
        if (root.isObject()) {
            const uint32_t selfPid = static_cast<uint32_t>(::getpid());
            auto collect = [&](const stillwater::json::Value *arr, uint32_t wsIdx, uint32_t fixedNum) {
                if (!arr || arr->kind != stillwater::json::Value::Array) return;
                for (const auto &w : arr->a) {
                    if (!w.isObject()) continue;
                    RunningWindowItem item;
                    item.id = static_cast<uint64_t>(w.num("id", 0));
                    item.appId = w.str("app_id");
                    item.title = w.str("title");
                    item.pid = static_cast<uint32_t>(w.num("pid", 0));
                    item.workspace = wsIdx;
                    item.fixed = fixedNum;
                    if (item.pid == selfPid && item.appId == "stillwater-settings") continue;
                    if (item.appId.empty() && item.title.empty()) continue;
                    item.detail = procWineDetail(item.pid, item.appId);
                    wsRunningWindows_.push_back(std::move(item));
                }
            };
            if (const auto *wss = root.get("workspaces"); wss && wss->kind == stillwater::json::Value::Array) {
                for (const auto &ws : wss->a) {
                    if (!ws.isObject()) continue;
                    collect(ws.get("windows"),
                            static_cast<uint32_t>(ws.num("id", 0)),
                            static_cast<uint32_t>(ws.num("fixed", 0)));
                }
            }
            collect(root.get("minimized"), 0, 0);
            collect(root.get("pip"), 0, 0);
        }
    }
    dirty_ = true;
}

void App::saveWorkspaceAssignmentsNow() {
    wsAssignments_ = stillwater::util::sanitizeWorkspaceAssignments(std::move(wsAssignments_));
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: workspace assignments were not saved."});
        return;
    }
    const std::string encoded = stillwater::util::encodeWorkspaceAssignmentsJson(wsAssignments_);
    const std::string reply = askWmLine("SET_WORKSPACE_ASSIGNMENTS " + encoded, "EVENT:WORKSPACE_ASSIGNMENTS ");
    if (!reply.empty()) {
        wsAssignWmOnline_ = true;
        return;
    }
    // Compositor offline: persist directly so changes take effect on next launch.
    const std::string path = stillwater::iface::configPath("workspace_assignments.json");
    if (!stillwater::util::saveWorkspaceAssignments(path, wsAssignments_)) {
        notify({Notice::Error, "Could not save workspace_assignments.json"});
    }
}

void App::saveWorkspaceReservedNow() {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: reserved workspaces were not saved."});
        return;
    }
    const std::string encoded = stillwater::util::encodeReservedWorkspacesJson(wsReserved_);
    if (!askWmLine("SET_WORKSPACE_RESERVED " + encoded, "EVENT:WORKSPACE_RESERVED ").empty()) {
        wsAssignWmOnline_ = true;
        return;
    }
    // Compositor offline: persist directly so it holds from the next start.
    if (!stillwater::util::saveReservedWorkspaces(stillwater::iface::configPath("workspace_reserved.json"), wsReserved_))
        notify({Notice::Error, "Could not save workspace_reserved.json"});
}

bool App::assignWorkspacesEvent(const Event &e) {
    std::string tail;
    if (e.is("assign/refresh")) {
        refreshWorkspaceAssignments();
        return true;
    }
    if (e.is("assign/app/clear")) {
        wsAssignAppEdit_.clear(monoMs());
        wsAssignDraftLabel_.clear();
        focus(12);
        return true;
    }
    if (e.is("assign/title/clear")) {
        wsAssignTitleEdit_.clear(monoMs());
        focus(13);
        return true;
    }
    if (e.under("assign/draftWs/", &tail)) {
        const int n = std::atoi(tail.c_str());
        if (n >= 1 && n <= 10) wsAssignDraftWorkspace_ = static_cast<uint32_t>(n);
        return true;
    }
    if (e.is("assign/draftFirst") || e.is("assign/draftFirst/sw")) {
        wsAssignDraftFirstOnly_ = !wsAssignDraftFirstOnly_;
        return true;
    }
    if (e.under("assign/picker/", &tail)) {
        wsAssignPickerTab_ = (tail == "installed") ? 1 : 0;
        if (wsAssignPickerTab_ == 1 && wsApps_) wsApps_->poll();
        return true;
    }
    if (e.under("assign/pickWin/", &tail)) {
        const size_t idx = static_cast<size_t>(std::atoi(tail.c_str()));
        if (idx < wsRunningWindows_.size()) {
            const auto &win = wsRunningWindows_[idx];
            wsAssignAppEdit_.set(win.appId, monoMs());
            wsAssignDraftLabel_ = !win.title.empty() && win.appId.empty() ? win.title : win.appId;
            if (!win.detail.empty() && !win.title.empty() && win.appId.empty()) {
                wsAssignTitleEdit_.set(win.title, monoMs());
            }
            focus(0);
        }
        return true;
    }
    if (e.under("assign/pickApp/", &tail)) {
        if (wsApps_) {
            if (auto cat = wsApps_->get()) {
                if (const auto *entry = cat->find(tail)) {
                    wsAssignAppEdit_.set(entry->key(), monoMs());
                    wsAssignDraftLabel_ = entry->name;
                    focus(0);
                }
            }
        }
        return true;
    }
    if (e.is("assign/add")) {
        const std::string appId = trimStr(wsAssignAppEdit_.text);
        const std::string title = trimStr(wsAssignTitleEdit_.text);
        if (appId.empty()) return true;

        std::string label = trimStr(wsAssignDraftLabel_);
        if (label.empty() && wsApps_) {
            if (auto cat = wsApps_->get()) {
                if (const auto *entry = cat->findLoose(appId)) label = entry->name;
            }
        }
        if (label.empty()) label = appId;

        bool updated = false;
        for (auto &r : wsAssignments_) {
            if (lowerStr(r.appId) == lowerStr(appId) && lowerStr(r.title) == lowerStr(title)) {
                r.label = label;
                r.workspace = wsAssignDraftWorkspace_;
                r.firstOnly = wsAssignDraftFirstOnly_;
                r.enabled = true;
                updated = true;
                break;
            }
        }
        if (!updated) {
            wsAssignments_.push_back({
                appId,
                label,
                title,
                wsAssignDraftWorkspace_,
                wsAssignDraftFirstOnly_,
                true,
            });
        }
        wsAssignAppEdit_.clear(monoMs());
        wsAssignTitleEdit_.clear(monoMs());
        wsAssignDraftLabel_.clear();
        focus(0);
        saveWorkspaceAssignmentsNow();
        notify({Notice::Success,
                label + " assigned to workspace " + std::to_string(wsAssignDraftWorkspace_) +
                    (wsAssignDraftFirstOnly_ ? " (first instance only)" : "")});
        return true;
    }
    if (e.under("assign/enable/", &tail)) {
        const size_t idx = static_cast<size_t>(std::atoi(tail.c_str()));
        if (idx < wsAssignments_.size()) {
            wsAssignments_[idx].enabled = !wsAssignments_[idx].enabled;
            saveWorkspaceAssignmentsNow();
        }
        return true;
    }
    if (e.under("assign/first/", &tail)) {
        const size_t idx = static_cast<size_t>(std::atoi(tail.c_str()));
        if (idx < wsAssignments_.size()) {
            wsAssignments_[idx].firstOnly = !wsAssignments_[idx].firstOnly;
            saveWorkspaceAssignmentsNow();
        }
        return true;
    }
    if (e.under("assign/del/", &tail)) {
        const size_t idx = static_cast<size_t>(std::atoi(tail.c_str()));
        if (idx < wsAssignments_.size()) {
            wsAssignments_.erase(wsAssignments_.begin() + static_cast<ptrdiff_t>(idx));
            saveWorkspaceAssignmentsNow();
        }
        return true;
    }
    if (e.under("assign/reserve/", &tail)) {
        const uint32_t bit = stillwater::util::reservedBit(static_cast<uint32_t>(std::atoi(tail.c_str())));
        if (bit) {
            wsReserved_ ^= bit;
            saveWorkspaceReservedNow();
        }
        return true;
    }
    if (e.under("assign/ws/", &tail)) {
        const size_t slash = tail.find('/');
        if (slash != std::string::npos) {
            const size_t idx = static_cast<size_t>(std::atoi(tail.substr(0, slash).c_str()));
            const int ws = std::atoi(tail.substr(slash + 1).c_str());
            if (idx < wsAssignments_.size() && ws >= 1 && ws <= 10) {
                wsAssignments_[idx].workspace = static_cast<uint32_t>(ws);
                saveWorkspaceAssignmentsNow();
            }
        }
        return true;
    }
    return false;
}

void App::assignWorkspaces(float x, float &y, float w) {
    if (!wsAssignLoaded_) refreshWorkspaceAssignments();
    const auto &P = ui_.pal();
    int iconBudget = 8;

    auto resolveIcon = [&](const std::string &appId, const std::string &iconName = {}) -> sk_sp<SkImage> {
        std::string path;
        if (!iconName.empty()) {
            path = stillwater::iface::themeIconPath(iconName, "Applications");
            if (path.empty()) path = stillwater::iface::iconPathFor(iconName);
        }
        if (path.empty() && !appId.empty()) path = stillwater::iface::iconPathFor(appId);
        return appIcon(path, iconBudget);
    };

    section("assign_workspaces", "Assign workspaces", x, y, w);
    const auto intro = wrap(
        ui_,
        "Automatically open Linux apps and Wine/Proton windows in a numbered workspace (Super+1..9, 0). "
        "Type an app ID or glob pattern (like notepad.exe or steam_app_*), or pick a running window below.",
        type::bodyMedium, w - 8.f, 3);
    y = lines(ui_, intro, x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;

    // ── Card 1: Add assignment ──
    {
        const float innerW = w - 2.f * kPad;
        const bool stackFields = innerW < 420.f;
        const float wsPickerH = measureWorkspacePickerRows(ui_, innerW);
        const auto tipLines = wrap(ui_, "Tip: Wine/Proton windows usually use the .exe filename or steam_app_<id> as their App ID.",
                                   type::bodySmall, innerW, 3);
        const float tipH = float(std::max<size_t>(1, tipLines.size())) * 16.f + 10.f;
        const ListRowSpec firstSpec{
            .icon = "looks_one",
            .text = "First instance only",
            .supportingText = stackFields ? "Only place the first window in the workspace"
                                          : "Only place the first open window in the designated workspace; extra windows open normally",
            .zoomHover = true,
            .trailingWidth = kSwitchW,
            .flags = kClick,
        };
        const float firstH = listRowHeight(firstSpec) + 8.f;
        const float headH = 44.f;
        const float fieldsH = (stackFields ? 136.f : 72.f) + tipH;
        const float wsBlockH = 30.f + wsPickerH + 12.f;
        const float footerH = 52.f;
        const float totalH = headH + fieldsH + 1.f + wsBlockH + 1.f + firstH + 1.f + footerH;
        card({x, y, w, totalH});

        label(ui_, "New workspace rule", {x + kPad, y + 12.f, innerW, 24.f}, type::titleSmall, P.colorOnSurface);
        float cy = y + headH;

        if (stackFields) {
            label(ui_, "App ID or pattern", {x + kPad, cy, innerW, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
            cy += 22.f;
            wsAssignAppBox_ = {x + kPad, cy, innerW, 38.f};
            auto appDisplay = wsAssignAppEdit_;
            if (focus_ == 12 && !preedit_.empty()) appDisplay.text.insert(appDisplay.cursor, preedit_);
            searchField(ui_, "assign/app", wsAssignAppBox_, appDisplay,
                        {.placeholder = "e.g. firefox, notepad.exe, steam_app_*", .focused = focus_ == 12});
            if (focus_ == 12) preedit(wsAssignAppBox_, wsAssignAppEdit_, false);
            cy += 46.f;

            label(ui_, "Title filter (optional)", {x + kPad, cy, innerW, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
            cy += 22.f;
            wsAssignTitleBox_ = {x + kPad, cy, innerW, 38.f};
            auto titleDisplay = wsAssignTitleEdit_;
            if (focus_ == 13 && !preedit_.empty()) titleDisplay.text.insert(titleDisplay.cursor, preedit_);
            searchField(ui_, "assign/title", wsAssignTitleBox_, titleDisplay,
                        {.placeholder = "Any title (or *glob*)", .focused = focus_ == 13});
            if (focus_ == 13) preedit(wsAssignTitleBox_, wsAssignTitleEdit_, false);
            cy += 46.f;
        } else {
            const float fieldW = std::max(140.f, (innerW - 12.f) * 0.56f);
            const float titleW = std::max(120.f, innerW - 12.f - fieldW);
            label(ui_, "App ID or pattern", {x + kPad, cy, fieldW, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
            label(ui_, "Title filter (optional)", {x + kPad + fieldW + 12.f, cy, titleW, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
            cy += 22.f;

            wsAssignAppBox_ = {x + kPad, cy, fieldW, 38.f};
            auto appDisplay = wsAssignAppEdit_;
            if (focus_ == 12 && !preedit_.empty()) appDisplay.text.insert(appDisplay.cursor, preedit_);
            searchField(ui_, "assign/app", wsAssignAppBox_, appDisplay,
                        {.placeholder = "e.g. firefox, notepad.exe, steam_app_*", .focused = focus_ == 12});
            if (focus_ == 12) preedit(wsAssignAppBox_, wsAssignAppEdit_, false);

            wsAssignTitleBox_ = {x + kPad + fieldW + 12.f, cy, titleW, 38.f};
            auto titleDisplay = wsAssignTitleEdit_;
            if (focus_ == 13 && !preedit_.empty()) titleDisplay.text.insert(titleDisplay.cursor, preedit_);
            searchField(ui_, "assign/title", wsAssignTitleBox_, titleDisplay,
                        {.placeholder = "Any title (or *glob*)", .focused = focus_ == 13});
            if (focus_ == 13) preedit(wsAssignTitleBox_, wsAssignTitleEdit_, false);
            cy += 50.f;
        }

        lines(ui_, tipLines, x + kPad, cy + 12.f, 16.f, type::bodySmall, P.colorOnSurfaceVariant);
        cy += tipH;

        drawDivider(ui_, x, cy, w);
        cy += 1.f;

        label(ui_, "Numbered workspace (1-10; Super+0 is 10)", {x + kPad, cy + 8.f, innerW, 20.f},
              type::labelSmall, P.colorOnSurfaceVariant);
        drawWorkspacePickerRows(ui_, "assign/draftWs", x + kPad, cy + 30.f, innerW, wsAssignDraftWorkspace_);
        cy += wsBlockH;

        drawDivider(ui_, x, cy, w);
        cy += 1.f;

        const Box swSlot = listRow(ui_, "assign/draftFirst", {x + 4.f, cy + 4.f, w - 8.f, firstH - 8.f}, firstSpec);
        toggleSwitch(ui_, "assign/draftFirst/sw", swSlot.x, swSlot.cy() - kSwitchH / 2.f, wsAssignDraftFirstOnly_, true, false);
        cy += firstH;

        drawDivider(ui_, x, cy, w);
        cy += 1.f;

        const PillSpec addBtn{
            .text = "Assign to workspace " + std::to_string(wsAssignDraftWorkspace_),
            .icon = "add",
            .variant = PillVariant::Filled,
            .compact = true,
            .zoomHover = true,
            .enabled = !trimStr(wsAssignAppEdit_.text).empty(),
        };
        const float aw = pillWidth(ui_, addBtn);
        pillButton(ui_, "assign/add", x + w - kPad - aw, cy + 10.f, addBtn);
        if (!wsAssignDraftLabel_.empty() && !wsAssignAppEdit_.text.empty()) {
            label(ui_, "Selected: " + wsAssignDraftLabel_,
                  {x + kPad, cy + 16.f, std::max(60.f, w - aw - 3.f * kPad), 20.f},
                  type::bodySmall, P.colorOnSurfaceVariant);
        }

        y += totalH + 16.f;
    }

    // ── Card 2: Quick pick from running windows or installed apps ──
    {
        const bool narrowTabs = (w - 2.f * kPad) < 420.f;
        const std::vector<Segment> tabs = {
            {"running", (narrowTabs ? "Running (" : "Running windows (") + std::to_string(wsRunningWindows_.size()) + ")"},
            {"installed", narrowTabs ? "Installed" : "Installed apps"},
        };
        const PillSpec refreshBtn{.text = "Refresh", .icon = "refresh", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float rw = pillWidth(ui_, refreshBtn);
        const float tabsW = segmentedWidth(ui_, tabs, 10.f);
        const bool stackHeader = wsAssignPickerTab_ == 0 && (tabsW + rw + 12.f > w - 2.f * kPad);

        std::vector<const stillwater::svc::AppEntry *> filteredApps;
        if (wsAssignPickerTab_ == 1 && wsApps_) {
            if (auto cat = wsApps_->get()) {
                const std::string q = lowerStr(trimStr(wsAssignAppEdit_.text));
                for (const auto &entry : cat->apps) {
                    if (q.empty() || lowerStr(entry.name).find(q) != std::string::npos ||
                        lowerStr(entry.id).find(q) != std::string::npos ||
                        lowerStr(entry.genericName).find(q) != std::string::npos) {
                        filteredApps.push_back(&entry);
                        if (filteredApps.size() >= 10) break;
                    }
                }
            }
        }

        const size_t shownCount = wsAssignPickerTab_ == 0 ? wsRunningWindows_.size() : filteredApps.size();
        const float rowH = 60.f;
        const float headerH = stackHeader ? 96.f : 56.f;
        const float bodyH = shownCount == 0 ? 64.f : (float(shownCount) * rowH + 8.f);
        card({x, y, w, headerH + 1.f + bodyH});

        segmented(ui_, "assign/picker", x + kPad, y + 10.f, tabs, wsAssignPickerTab_ == 0 ? "running" : "installed", true, 10.f);
        if (wsAssignPickerTab_ == 0) {
            const float rx = stackHeader ? (x + kPad) : (x + w - kPad - rw);
            const float ry = stackHeader ? (y + 54.f) : (y + 12.f);
            pillButton(ui_, "assign/refresh", rx, ry, refreshBtn);
        }
        float py = y + headerH;
        drawDivider(ui_, x, py, w);
        py += 1.f;

        if (wsAssignPickerTab_ == 0) {
            if (wsRunningWindows_.empty()) {
                listRow(ui_, "assign/noRunning", {x + 4.f, py + 4.f, w - 8.f, 56.f}, {
                    .icon = wsAssignWmOnline_ ? "desktop_windows" : "cloud_off",
                    .text = wsAssignWmOnline_ ? "No other running windows" : "Could not reach Stillwater WM",
                    .supportingText = wsAssignWmOnline_
                        ? "Open a Linux or Wine/Proton app and click Refresh to inspect its app ID."
                        : "Rules still save to workspace_assignments.json.",
                    .flags = kNoHover,
                });
            } else {
                py += 4.f;
                for (size_t i = 0; i < wsRunningWindows_.size(); ++i) {
                    const auto &win = wsRunningWindows_[i];
                    std::string sub = win.appId.empty() ? "(no app_id)" : win.appId;
                    if (!win.detail.empty()) sub += " · " + win.detail;
                    if (win.fixed == stillwater::util::kAgentWorkspace) sub += " · Agent's workspace";
                    else if (win.fixed == stillwater::util::kGameWorkspace) sub += " · Game workspace";
                    else if (win.fixed >= 1) sub += " · Fixed #" + std::to_string(win.fixed);
                    else if (win.workspace >= 1) sub += " · WS " + std::to_string(win.workspace);

                    const sk_sp<SkImage> img = resolveIcon(win.appId);
                    const PillSpec pickBtn{.text = "Select", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
                    const float pw = pillWidth(ui_, pickBtn);
                    const Box slot = listRow(ui_, "assign/pickWin/" + std::to_string(i), {x + 4.f, py, w - 8.f, rowH - 4.f}, {
                        .icon = img ? "" : (endsWithCi(win.appId, ".exe") ? "sports_esports" : "web_asset"),
                        .image = img,
                        .text = win.title.empty() ? win.appId : win.title,
                        .supportingText = sub,
                        .zoomHover = true,
                        .trailingWidth = pw + 8.f,
                        .flags = kClick,
                    });
                    pillButton(ui_, "assign/pickWin/" + std::to_string(i), slot.x + 8.f, slot.cy() - pillHeight(pickBtn) / 2.f, pickBtn);
                    py += rowH;
                }
            }
        } else {
            if (filteredApps.empty()) {
                listRow(ui_, "assign/noApps", {x + 4.f, py + 4.f, w - 8.f, 56.f}, {
                    .icon = "apps",
                    .text = "No matching installed apps",
                    .supportingText = "Type a name or ID in App ID or pattern above to filter.",
                    .flags = kNoHover,
                });
            } else {
                py += 4.f;
                for (const auto *entry : filteredApps) {
                    const sk_sp<SkImage> img = resolveIcon(entry->key(), entry->iconName);
                    const PillSpec pickBtn{.text = "Select", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
                    const float pw = pillWidth(ui_, pickBtn);
                    const Box slot = listRow(ui_, "assign/pickApp/" + entry->id, {x + 4.f, py, w - 8.f, rowH - 4.f}, {
                        .icon = img ? "" : "apps",
                        .image = img,
                        .text = entry->name,
                        .supportingText = entry->key(),
                        .zoomHover = true,
                        .trailingWidth = pw + 8.f,
                        .flags = kClick,
                    });
                    pillButton(ui_, "assign/pickApp/" + entry->id, slot.x + 8.f, slot.cy() - pillHeight(pickBtn) / 2.f, pickBtn);
                    py += rowH;
                }
            }
        }
        y += headerH + 1.f + bodyH + 24.f;
    }

    // ── Section 2: Assigned apps ──
    section("assigned", "Assigned apps", x, y, w);
    if (wsAssignments_.empty()) {
        card({x, y, w, 68.f});
        listRow(ui_, "assign/empty", {x + 4.f, y + 6.f, w - 8.f, 56.f}, {
            .icon = "workspaces",
            .text = "No workspace assignments yet",
            .supportingText = "Add an app above or select a running window to open it in a numbered workspace.",
            .flags = kNoHover,
        });
        y += 68.f + 16.f;
        reservedWorkspacesCard(x, y, w);
        return;
    }

    for (size_t i = 0; i < wsAssignments_.size(); ++i) {
        const auto &r = wsAssignments_[i];
        const std::string idx = std::to_string(i);
        const std::string titleText = r.label.empty() ? r.appId : r.label;
        std::string sub = r.appId;
        if (!r.title.empty()) sub += " · title: " + r.title;

        const float wsPickerH = measureWorkspacePickerRows(ui_, w - 2.f * kPad);
        const ListRowSpec firstSpec{
            .icon = "looks_one",
            .text = "First instance only",
            .supportingText = "Only place the first open window in workspace " + std::to_string(r.workspace),
            .zoomHover = true,
            .enabled = r.enabled,
            .trailingWidth = kSwitchW,
            .flags = kClick,
        };
        const float headH = 64.f;
        const float wsBlockH = 30.f + wsPickerH + 12.f;
        const float firstH = listRowHeight(firstSpec) + 8.f;
        const float cardH = headH + 1.f + wsBlockH + 1.f + firstH;
        card({x, y, w, cardH});

        const PillSpec delBtn{
            .text = "Remove",
            .icon = "delete",
            .variant = PillVariant::Text,
            .destructive = true,
            .compact = true,
            .zoomHover = true,
        };
        const float dw = pillWidth(ui_, delBtn);
        const float delX = x + w - kPad - dw;
        const float swX = delX - 12.f - kSwitchW;

        const sk_sp<SkImage> img = resolveIcon(r.appId);
        if (img) {
            ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(x + kPad, y + 18.f, 28.f, 28.f),
                                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
        } else {
            glyph(ui_, endsWithCi(r.appId, ".exe") ? "sports_esports" : "workspaces",
                  x + kPad + 14.f, y + 32.f, 22.f, r.enabled ? P.primary : P.colorOnSurfaceVariant);
        }
        const float textX = x + kPad + 40.f;
        const float textW = std::max(80.f, swX - textX - 12.f);
        label(ui_, titleText, {textX, y + 12.f, textW, 22.f}, type::titleSmall,
              r.enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.5f));
        label(ui_, sub, {textX, y + 34.f, textW, 18.f}, type::bodySmall,
              r.enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurfaceVariant, 0.5f));

        toggleSwitch(ui_, "assign/enable/" + idx, swX, y + 18.f, r.enabled, true, true);
        pillButton(ui_, "assign/del/" + idx, delX, y + 16.f, delBtn);

        float ry = y + headH;
        drawDivider(ui_, x, ry, w);
        ry += 1.f;

        label(ui_, "Designated workspace", {x + kPad, ry + 8.f, w - 2.f * kPad, 20.f},
              type::labelSmall, P.colorOnSurfaceVariant);
        drawWorkspacePickerRows(ui_, "assign/ws/" + idx, x + kPad, ry + 30.f, w - 2.f * kPad, r.workspace);
        ry += wsBlockH;

        drawDivider(ui_, x, ry, w);
        ry += 1.f;

        const Box swSlot = listRow(ui_, "assign/first/" + idx, {x + 4.f, ry + 4.f, w - 8.f, firstH - 8.f}, firstSpec);
        toggleSwitch(ui_, "assign/first/" + idx + "/sw", swSlot.x, swSlot.cy() - kSwitchH / 2.f, r.firstOnly, r.enabled, false);

        y += cardH + 12.f;
    }
    y += 12.f;
    reservedWorkspacesCard(x, y, w);
}

// Reserved workspaces: a chip per numbered workspace; a reserved one opens only the windows its
// rules send there. What each holds for is listed below the chips.
void App::reservedWorkspacesCard(float x, float &y, float w) {
    const auto &P = ui_.pal();
    section("reserved_workspaces", "Reserved workspaces", x, y, w);
    const auto intro = wrap(
        ui_,
        "A reserved workspace opens only the apps assigned to it above. Any other new window opens "
        "outside it, on the strip. You can still drag a window in, or move it with Super+Shift+number.",
        type::bodyMedium, w - 8.f, 4);
    y = lines(ui_, intro, x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;

    const float innerW = w - 2.f * kPad;
    std::vector<std::pair<uint32_t, ChipSpec>> chips;
    for (uint32_t n = 1; n <= stillwater::util::kMaxAssignedWorkspace; ++n) {
        const bool on = (wsReserved_ & stillwater::util::reservedBit(n)) != 0;
        chips.push_back({n, {.text = std::to_string(n), .checkable = true, .selected = on}});
    }
    // Rows of chips as wide as the card allows.
    std::vector<int> rowOf(chips.size());
    {
        float cx = 0.f;
        int row = 0;
        for (size_t i = 0; i < chips.size(); ++i) {
            const float cw = chipWidth(ui_, chips[i].second);
            if (cx > 0.f && cx + cw > innerW) cx = 0.f, ++row;
            rowOf[i] = row;
            cx += cw + 6.f;
        }
    }
    const int rows = chips.empty() ? 0 : rowOf.back() + 1;

    // One line per reserved workspace: the apps that still open there.
    std::vector<std::string> notes;
    for (uint32_t n = 1; n <= stillwater::util::kMaxAssignedWorkspace; ++n) {
        if (!(wsReserved_ & stillwater::util::reservedBit(n))) continue;
        std::string apps;
        for (const auto &r : wsAssignments_) {
            if (!r.enabled || r.workspace != n) continue;
            if (!apps.empty()) apps += ", ";
            apps += r.label.empty() ? r.appId : r.label;
        }
        notes.push_back("Workspace " + std::to_string(n) + ": " +
                        (apps.empty() ? "no app is assigned, so nothing opens there by itself" : "only " + apps));
    }
    std::vector<std::string> noteLines;
    for (const auto &n : notes) {
        auto l = wrap(ui_, n, type::bodySmall, innerW, 2);
        noteLines.insert(noteLines.end(), l.begin(), l.end());
    }
    const float chipsH = float(rows) * 40.f;
    const float notesH = noteLines.empty() ? 0.f : 16.f + float(noteLines.size()) * 18.f;
    const float cardH = 44.f + chipsH + notesH + 12.f;
    card({x, y, w, cardH});
    label(ui_, "Only assigned apps open on", {x + kPad, y + 12.f, innerW, 24.f}, type::titleSmall, P.colorOnSurface);

    float cy = y + 44.f, cx = x + kPad;
    int row = 0;
    for (size_t i = 0; i < chips.size(); ++i) {
        if (rowOf[i] != row) row = rowOf[i], cx = x + kPad, cy += 40.f;
        cx += chip(ui_, "assign/reserve/" + std::to_string(chips[i].first), cx, cy, chips[i].second) + 6.f;
    }
    cy = y + 44.f + chipsH;
    if (!noteLines.empty()) {
        drawDivider(ui_, x, cy + 2.f, w);
        lines(ui_, noteLines, x + kPad, cy + 18.f, 18.f, type::bodySmall, P.colorOnSurfaceVariant);
    }
    y += cardH + 16.f;
}

}  // namespace settings
