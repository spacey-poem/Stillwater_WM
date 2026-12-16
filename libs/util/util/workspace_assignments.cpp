#include "util/workspace_assignments.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fnmatch.h>
#include <fstream>
#include <sstream>

namespace stillwater::util {

namespace {

namespace fs = std::filesystem;

std::string trim(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

std::string lowerStr(std::string_view sv) {
    std::string out(sv);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool hasGlobChars(std::string_view s) {
    return s.find('*') != std::string_view::npos || s.find('?') != std::string_view::npos ||
           s.find('[') != std::string_view::npos;
}

std::string stripDesktopSuffix(std::string_view sv) {
    const std::string low = lowerStr(sv);
    if (low.size() > 8 && low.compare(low.size() - 8, 8, ".desktop") == 0) {
        return std::string(sv.substr(0, sv.size() - 8));
    }
    return std::string(sv);
}

bool endsWithWindowsExt(std::string_view low) {
    return (low.size() > 4 && low.compare(low.size() - 4, 4, ".exe") == 0) ||
           (low.size() > 4 && low.compare(low.size() - 4, 4, ".msi") == 0);
}

bool appIdMatches(std::string_view ruleAppId, std::string_view winAppId, std::string_view catalogAppKey) {
    if (ruleAppId.empty()) return false;
    if (hasGlobChars(ruleAppId)) {
        const std::string pat = stripDesktopSuffix(ruleAppId);
        const std::string win = stripDesktopSuffix(winAppId);
        if (!win.empty() && ::fnmatch(pat.c_str(), win.c_str(), FNM_CASEFOLD) == 0) return true;
        if (!catalogAppKey.empty()) {
            const std::string cat = stripDesktopSuffix(catalogAppKey);
            if (::fnmatch(pat.c_str(), cat.c_str(), FNM_CASEFOLD) == 0) return true;
        }
        return false;
    }

    const std::string rk = lowerStr(stripDesktopSuffix(ruleAppId));
    const std::string wk = lowerStr(stripDesktopSuffix(winAppId));
    const std::string ck = lowerStr(stripDesktopSuffix(catalogAppKey));
    if (rk.empty()) return false;
    if (!wk.empty() && rk == wk) return true;
    if (!ck.empty() && rk == ck) return true;

    // Reverse-DNS desktop ID (e.g. "org.mozilla.firefox") matching a short app_id ("firefox").
    if (!wk.empty() && wk.find('.') == std::string::npos && !endsWithWindowsExt(rk)) {
        const size_t dots = static_cast<size_t>(std::count(rk.begin(), rk.end(), '.'));
        const size_t lastDot = rk.rfind('.');
        if (dots >= 2 && lastDot != std::string::npos && lastDot + 1 < rk.size()) {
            if (wk == rk.substr(lastDot + 1)) return true;
        }
    }
    return false;
}

bool titleMatches(std::string_view ruleTitle, std::string_view winTitle) {
    if (ruleTitle.empty()) return true;
    if (hasGlobChars(ruleTitle)) {
        const std::string pat(ruleTitle);
        const std::string tit(winTitle);
        return ::fnmatch(pat.c_str(), tit.c_str(), FNM_CASEFOLD) == 0;
    }
    return lowerStr(winTitle).find(lowerStr(ruleTitle)) != std::string::npos;
}

}  // namespace

std::vector<WorkspaceAssignment> sanitizeWorkspaceAssignments(std::vector<WorkspaceAssignment> items) {
    std::vector<WorkspaceAssignment> out;
    out.reserve(items.size());
    for (auto &r : items) {
        r.appId = trim(r.appId);
        r.label = trim(r.label);
        r.title = trim(r.title);
        if (r.appId.empty()) continue;
        r.workspace = std::clamp(r.workspace, kMinAssignedWorkspace, kMaxAssignedWorkspace);
        out.push_back(std::move(r));
    }
    return out;
}

std::string encodeWorkspaceAssignmentsJson(const std::vector<WorkspaceAssignment> &items) {
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < items.size(); ++i) {
        const auto &r = items[i];
        if (i) o << ',';
        o << "{\"app_id\":" << stillwater::json::quote(r.appId)
          << ",\"label\":" << stillwater::json::quote(r.label)
          << ",\"title\":" << stillwater::json::quote(r.title)
          << ",\"workspace\":" << std::clamp(r.workspace, kMinAssignedWorkspace, kMaxAssignedWorkspace)
          << ",\"first_only\":" << (r.firstOnly ? "true" : "false")
          << ",\"enabled\":" << (r.enabled ? "true" : "false") << '}';
    }
    o << ']';
    return o.str();
}

std::vector<WorkspaceAssignment> parseWorkspaceAssignmentsJson(std::string_view text, bool *ok) {
    const stillwater::json::Value root = stillwater::json::parse(text);
    if (root.kind != stillwater::json::Value::Array) {
        if (ok) *ok = false;
        return {};
    }
    std::vector<WorkspaceAssignment> out;
    for (const auto &v : root.a) {
        if (!v.isObject()) continue;
        WorkspaceAssignment r;
        r.appId = v.str("app_id");
        if (r.appId.empty()) r.appId = v.str("appId");
        r.label = v.str("label");
        r.title = v.str("title");
        r.workspace = static_cast<uint32_t>(std::clamp(int(v.num("workspace", 1.0)),
                                                       int(kMinAssignedWorkspace),
                                                       int(kMaxAssignedWorkspace)));
        if (const auto *fo = v.get("first_only"); fo && fo->kind == stillwater::json::Value::Bool) r.firstOnly = fo->b;
        else if (const auto *fo2 = v.get("firstOnly"); fo2 && fo2->kind == stillwater::json::Value::Bool) r.firstOnly = fo2->b;
        if (const auto *en = v.get("enabled"); en && en->kind == stillwater::json::Value::Bool) r.enabled = en->b;
        out.push_back(std::move(r));
    }
    if (ok) *ok = true;
    return sanitizeWorkspaceAssignments(std::move(out));
}

std::vector<WorkspaceAssignment> loadWorkspaceAssignments(const std::string &path) {
    if (path.empty()) return {};
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    bool ok = false;
    auto list = parseWorkspaceAssignmentsJson(ss.str(), &ok);
    return ok ? list : std::vector<WorkspaceAssignment>{};
}

namespace {
bool writeAtomically(const std::string &path, const std::string &line) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path target(path);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    const fs::path tmp = target.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << line << '\n';
        if (!out.good()) return false;
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}
}  // namespace

bool saveWorkspaceAssignments(const std::string &path, const std::vector<WorkspaceAssignment> &items) {
    return writeAtomically(path, encodeWorkspaceAssignmentsJson(sanitizeWorkspaceAssignments(items)));
}

std::string encodeReservedWorkspacesJson(uint32_t mask) {
    std::string o = "[";
    for (uint32_t n = kMinAssignedWorkspace; n <= kMaxAssignedWorkspace; ++n) {
        if (!(mask & reservedBit(n))) continue;
        if (o.size() > 1) o += ',';
        o += std::to_string(n);
    }
    return o + "]";
}

uint32_t parseReservedWorkspacesJson(std::string_view text, bool *ok) {
    const stillwater::json::Value root = stillwater::json::parse(text);
    if (root.kind != stillwater::json::Value::Array) {
        if (ok) *ok = false;
        return 0;
    }
    uint32_t mask = 0;
    for (const auto &v : root.a)
        if (v.kind == stillwater::json::Value::Number && v.n >= 1 && v.n <= kMaxAssignedWorkspace)
            mask |= reservedBit(static_cast<uint32_t>(v.n));
    if (ok) *ok = true;
    return mask;
}

uint32_t loadReservedWorkspaces(const std::string &path) {
    if (path.empty()) return 0;
    std::ifstream in(path);
    if (!in) return 0;
    std::ostringstream ss;
    ss << in.rdbuf();
    return parseReservedWorkspacesJson(ss.str());
}

bool saveReservedWorkspaces(const std::string &path, uint32_t mask) {
    return writeAtomically(path, encodeReservedWorkspacesJson(mask & kReservedMask));
}

std::string encodeMonitorWorkspacesJson(const MonitorWorkspaces &map) {
    std::string o = "{";
    for (const auto &[name, n] : map) {
        if (o.size() > 1) o += ',';
        o += stillwater::json::quote(name) + ":" + std::to_string(n);
    }
    return o + "}";
}

MonitorWorkspaces parseMonitorWorkspacesJson(std::string_view text, bool *ok) {
    const stillwater::json::Value root = stillwater::json::parse(text);
    if (ok) *ok = root.isObject();
    MonitorWorkspaces map;
    for (const auto &[name, v] : root.o)
        if (v.kind == stillwater::json::Value::Number && v.n >= kMinAssignedWorkspace && v.n <= kMaxAssignedWorkspace)
            setMonitorWorkspace(map, name, static_cast<uint32_t>(v.n));
    return map;
}

MonitorWorkspaces loadMonitorWorkspaces(const std::string &path) {
    std::ifstream in(path);
    if (path.empty() || !in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return parseMonitorWorkspacesJson(ss.str());
}

bool saveMonitorWorkspaces(const std::string &path, const MonitorWorkspaces &map) {
    return writeAtomically(path, encodeMonitorWorkspacesJson(map));
}

bool setMonitorWorkspace(MonitorWorkspaces &map, const std::string &name, uint32_t n) {
    if (name.empty() || n > kMaxAssignedWorkspace) return false;
    std::erase_if(map, [&](const auto &e) { return e.first == name || e.second == n; });
    if (n) map[name] = n;
    return true;
}

bool assignmentMatchesWindow(const WorkspaceAssignment &rule,
                             std::string_view winAppId,
                             std::string_view winTitle,
                             std::string_view catalogAppKey) {
    if (!rule.enabled) return false;
    if (!appIdMatches(rule.appId, winAppId, catalogAppKey)) return false;
    return titleMatches(rule.title, winTitle);
}

}  // namespace stillwater::util
