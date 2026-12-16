#include "app.hpp"

#include <algorithm>
#include <ctime>
#include <map>

namespace settings {
using namespace kit;
using stillwater::svc::CleanupItem;
using stillwater::svc::DiskCleanup;
using stillwater::ui::Rgba;

namespace {

std::string categoryIcon(const std::string &cat) {
    if (cat == "Package manager") return "inventory_2";
    if (cat == "Browser") return "language";
    if (cat == "Developer tools") return "terminal";
    if (cat == "Application cache") return "apps";
    if (cat == "Desktop cache") return "desktop_windows";
    if (cat == "Logs") return "receipt_long";
    if (cat == "Trash") return "delete";
    if (cat == "Toolchain") return "construction";
    if (cat == "Runtime") return "memory";
    if (cat == "Container") return "deployed_code";
    if (cat == "Kernel") return "developer_board";
    if (cat == "Build output") return "build";
    if (cat == "Large file") return "draft";
    return "folder_delete";
}

std::string formatAgo(int64_t t) {
    if (t <= 0) return "never";
    const int64_t secs = int64_t(std::time(nullptr)) - t;
    if (secs < 90) return "just now";
    if (secs < 3600) return std::to_string(std::max<int64_t>(1, secs / 60)) + " min ago";
    if (secs < 86400) return std::to_string(secs / 3600) + " h ago";
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[24];
    std::strftime(buf, sizeof buf, "%e %b", &tm);
    std::string s = buf;
    if (!s.empty() && s[0] == ' ') s.erase(0, 1);
    return s;
}

}  // namespace

const stillwater::svc::CleanupSnapshot &App::cleanupView() {
    if (settingsd_.cleanup().connected) return settingsd_.cleanup();
    if (!localCleanup_) {
        localCleanup_ = std::make_unique<DiskCleanup>();
        localCleanupSnap_ = localCleanup_->snapshot();
    } else {
        localCleanup_->take(localCleanupSnap_);
    }
    return localCleanupSnap_;
}

bool App::cliAgentEvent(const Event &e) {
    const auto &c = cleanupView();
    const std::string curSelected = c.selectedAgent;
    std::string id;
    if (e.under("cleanup/agent/", &id)) {
        DiskCleanup::saveAgentConfig({id, cleanupCmdEdit_.text});
        if (settingsd_.cleanup().connected) settingsd_.cleanupDo("agent " + id + " " + cleanupCmdEdit_.text, "CLI agent");
        else if (localCleanup_) { localCleanup_->setAgent(id, cleanupCmdEdit_.text); localCleanup_->take(localCleanupSnap_); }
        return true;
    }
    if (e.is("cleanup/custom")) {
        focus(18);
        return true;
    }
    if (e.is("cleanup/custom/clear")) {
        cleanupCmdEdit_.clear(stillwater::svc::monoMs());
        DiskCleanup::saveAgentConfig({curSelected, ""});
        if (settingsd_.cleanup().connected) settingsd_.cleanupDo("agent " + curSelected, "CLI agent");
        else if (localCleanup_) { localCleanup_->setAgent(curSelected, ""); localCleanup_->take(localCleanupSnap_); }
        focus(18);
        return true;
    }
    if (e.is("cleanup/custom/save")) {
        DiskCleanup::saveAgentConfig({"custom", cleanupCmdEdit_.text});
        if (settingsd_.cleanup().connected) settingsd_.cleanupDo("agent custom " + cleanupCmdEdit_.text, "CLI agent");
        else if (localCleanup_) { localCleanup_->setAgent("custom", cleanupCmdEdit_.text); localCleanup_->take(localCleanupSnap_); }
        focus(0);
        return true;
    }
    return false;
}

bool App::diskCleanupEvent(const Event &e) {
    if (cliAgentEvent(e)) return true;
    const auto &c = cleanupView();
    const bool useDaemon = settingsd_.cleanup().connected;
    if (e.is("cleanup/scan")) {
        if (c.selectedAgent == "custom") {
            if (useDaemon) settingsd_.cleanupDo("agent custom " + cleanupCmdEdit_.text, "Disk cleanup");
            else localCleanup_->setAgent("custom", cleanupCmdEdit_.text);
        }
        if (useDaemon) settingsd_.cleanupDo("scan", "Disk cleanup");
        else { localCleanup_->startScan(); localCleanup_->take(localCleanupSnap_); }
        return true;
    }
    if (e.is("cleanup/cancel")) {
        if (useDaemon) settingsd_.cleanupDo("cancel", "Disk cleanup");
        else { localCleanup_->cancelScan(); localCleanup_->take(localCleanupSnap_); }
        return true;
    }
    if (e.is("cleanup/report")) {
        if (useDaemon) settingsd_.cleanupDo("report", "Disk cleanup");
        else { localCleanup_->writeReport(); localCleanup_->take(localCleanupSnap_); }
        return true;
    }
    if (e.is("cleanup/clear")) {
        if (useDaemon) settingsd_.cleanupDo("clear", "Disk cleanup");
        else { localCleanup_->clearItems(); localCleanup_->take(localCleanupSnap_); }
        return true;
    }
    std::string itemId;
    if (e.under("cleanup/run/", &itemId)) {
        for (const auto &it : c.items) {
            if (it.id == itemId && !it.command.empty()) {
                cleanupRunningId_ = it.id;
                cleanupFreeBefore_ = c.freeBytes;
                std::string cmd = it.command;
                if (it.elevated && cmd.rfind("sudo ", 0) != 0) cmd = "sudo " + cmd;
                openTerminal(cmd);
                break;
            }
        }
        return true;
    }
    if (e.under("cleanup/done/", &itemId)) {
        for (const auto &it : c.items) {
            if (it.id == itemId) {
                const bool nextDone = it.state != "done";
                if (!useDaemon && nextDone && cleanupRunningId_ == itemId) localCleanup_->refreshSpace();
                const int64_t delta = (nextDone && cleanupRunningId_ == itemId && cleanupFreeBefore_ > 0)
                    ? std::max<int64_t>(0, cleanupView().freeBytes - cleanupFreeBefore_)
                    : 0;
                if (useDaemon) {
                    settingsd_.cleanupDo("mark " + itemId + " " + (nextDone ? "done" : "pending") + " " + std::to_string(delta),
                                         "Disk cleanup");
                } else {
                    localCleanup_->markItemState(itemId, nextDone ? "done" : "pending", delta);
                    localCleanup_->take(localCleanupSnap_);
                }
                if (cleanupRunningId_ == itemId) cleanupRunningId_.clear();
                break;
            }
        }
        return true;
    }
    return false;
}

void App::cliAgentCard(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &c = settingsd_.cleanup();

    std::string selectedAgent, customCommand, activeAgent;
    std::vector<stillwater::svc::CleanupAgentInfo> agents;
    if (c.connected) {
        selectedAgent = c.selectedAgent;
        customCommand = c.customCommand;
        activeAgent = c.activeAgent;
        agents = c.agents;
    } else {
        const auto cfg = DiskCleanup::loadAgentConfig();
        selectedAgent = cfg.selectedAgent;
        customCommand = cfg.customCommand;
        agents = DiskCleanup::detectAgents();
        DiskCleanup::resolveAgentCommand(cfg, &activeAgent);
    }

    const std::vector<Segment> agentOpts = {
        {"auto", "Auto"},
        {"agy", "agy"},
        {"claude", "Claude"},
        {"codex", "Codex"},
        {"custom", "Custom"},
    };
    const bool isCustom = selectedAgent == "custom";
    const float agentCardH = isCustom ? 148.f : 92.f;
    card({x, y, w, agentCardH});
    segmented(ui_, "cleanup/agent", x + 16.f, y + 14.f, agentOpts, selectedAgent, true);

    std::string agentStatus;
    Rgba statusCol = P.colorOnSurfaceVariant;
    if (isCustom) {
        agentStatus = customCommand.empty()
            ? "Enter a CLI command template (use {prompt} where the prompt should go, or it will be appended)."
            : "Custom command: " + customCommand;
    } else if (!activeAgent.empty()) {
        for (const auto &a : agents) {
            if (a.id == activeAgent) {
                agentStatus = "Ready: " + a.label + " (" + a.path + ")";
                break;
            }
        }
    } else {
        agentStatus = selectedAgent == "auto"
            ? "No supported CLI found (agy, claude, codex). Install one or choose Custom."
            : selectedAgent + " was not found in PATH or ~/.local/bin.";
        statusCol = P.errorColor;
    }
    label(ui_, elided(ui_, agentStatus, type::bodySmall, w - 32.f), {x + 16.f, y + 60.f, w - 32.f, 20.f},
          type::bodySmall, statusCol);

    if (isCustom) {
        const PillSpec saveSpec{.text = "Save", .variant = PillVariant::Tonal, .zoomHover = true};
        const float sw = pillWidth(ui_, saveSpec);
        cleanupCmdBox_ = {x + 16.f, y + 92.f, std::max(120.f, w - 44.f - sw), 40.f};
        auto disp = cleanupCmdEdit_;
        if (focus_ == 18 && !preedit_.empty()) disp.text.insert(disp.cursor, preedit_);
        searchField(ui_, "cleanup/custom", cleanupCmdBox_, disp,
                    {.placeholder = "e.g. gemini -p {prompt}", .focused = focus_ == 18});
        if (focus_ == 18) preedit(cleanupCmdBox_, cleanupCmdEdit_, false);
        pillButton(ui_, "cleanup/custom/save", x + w - 16.f - sw, y + 94.f, saveSpec);
    }
    y += agentCardH + 16.f;
}

void App::diskCleanup(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &c = cleanupView();
    const bool useDaemon = settingsd_.cleanup().connected;

    if (!cleanupRunningId_.empty() && term_ && !term_->busy()) {
        if (useDaemon) {
            settingsd_.cleanupDo("refresh");
        } else if (localCleanup_) {
            localCleanup_->refreshSpace();
            localCleanup_->take(localCleanupSnap_);
        }
        const int64_t delta = cleanupFreeBefore_ > 0
            ? std::max<int64_t>(0, cleanupView().freeBytes - cleanupFreeBefore_)
            : 0;
        if (useDaemon) {
            settingsd_.cleanupDo("mark " + cleanupRunningId_ + " done " + std::to_string(delta));
        } else if (localCleanup_) {
            localCleanup_->markItemState(cleanupRunningId_, "done", delta);
            localCleanup_->take(localCleanupSnap_);
        }
        cleanupRunningId_.clear();
    }

    // ── Header ──
    section("disk_cleanup", "Disk cleanup", x, y, w);
    const auto intro = wrap(ui_, "Audit caches, toolchains, logs, and large files in the background using your preferred CLI agent. "
                                 "Scans are read-only; cleanup commands run in the built-in terminal overlay.",
                            type::bodySmall, w - 8.f, 4);
    y = lines(ui_, intro, x + 4.f, y + 6.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant) + 14.f;

    // ── CLI Agent selector ──
    section("cleanup_agent", "CLI agent", x, y, w);
    cliAgentCard(x, y, w);
    const bool isCustom = c.selectedAgent == "custom";
    y += 2.f;

    // ── Space & Scan card ──
    const bool scanning = c.scanState == "running";
    int64_t reclaimable = 0;
    for (const auto &it : c.items) {
        if (it.state != "done" && it.blocked.empty()) reclaimable += it.bytes;
    }
    const bool hasStatusLine = scanning || !c.scanError.empty() || c.scanTime > 0;
    const float spaceCardH = hasStatusLine ? 156.f : 132.f;
    card({x, y, w, spaceCardH});

    const float ix = x + 18.f, iw = w - 36.f;
    float cy = y + 16.f;
    const std::string spaceText = c.totalBytes > 0
        ? DiskCleanup::formatSize(c.freeBytes) + " free of " + DiskCleanup::formatSize(c.totalBytes)
        : "Disk space unavailable";
    label(ui_, spaceText, {ix, cy, iw, 24.f}, type::titleMedium.tnum(), P.colorOnSurface);
    if (reclaimable > 0) {
        label(ui_, DiskCleanup::formatSize(reclaimable) + " reclaimable",
              {ix, cy, iw, 24.f}, type::bodyMedium.tnum(), P.primary, Align::Right);
    }
    cy += 30.f;

    const double usedFrac = c.totalBytes > 0
        ? std::clamp(1.0 - double(c.freeBytes) / double(c.totalBytes), 0.0, 1.0)
        : 0.0;
    fill(ui_, {ix, cy, iw, 6.f}, 3.f, P.surfaceContainerHighest);
    if (usedFrac > 0.0) {
        fill(ui_, {ix, cy, std::max(6.f, iw * float(usedFrac)), 6.f}, 3.f,
             usedFrac > 0.9 ? P.errorColor : P.primary);
    }
    cy += 16.f;

    if (hasStatusLine) {
        std::string st;
        Rgba stCol = P.colorOnSurfaceVariant;
        if (scanning) {
            st = c.scanActivity.empty() ? "Scanning…" : c.scanActivity;
            stCol = P.primary;
        } else if (!c.scanError.empty()) {
            st = c.scanError;
            stCol = P.errorColor;
        } else {
            st = "Last scan " + formatAgo(c.scanTime);
            if (c.freedBytes > 0) st += " · Freed " + DiskCleanup::formatSize(c.freedBytes) + " this session";
        }
        label(ui_, elided(ui_, st, type::bodySmall, iw), {ix, cy, iw, 20.f}, type::bodySmall, stCol);
        cy += 24.f;
    }

    float bx = ix;
    if (scanning) {
        const PillSpec cancelSpec{.text = "Cancel scan", .icon = "stop", .variant = PillVariant::Tonal, .zoomHover = true};
        pillButton(ui_, "cleanup/cancel", bx, cy + 4.f, cancelSpec);
    } else {
        const PillSpec scanSpec{
            .text = c.items.empty() ? "Scan disk" : "Rescan",
            .icon = "search",
            .variant = PillVariant::Filled,
            .zoomHover = true,
            .enabled = !c.activeAgent.empty() || (isCustom && !c.customCommand.empty()),
        };
        pillButton(ui_, "cleanup/scan", bx, cy + 4.f, scanSpec);
        bx += pillWidth(ui_, scanSpec) + 10.f;

        if (!c.items.empty()) {
            const PillSpec repSpec{
                .text = c.reportState == "writing" ? "Writing report…" : "Write report",
                .icon = "summarize",
                .variant = PillVariant::Tonal,
                .zoomHover = true,
                .enabled = c.reportState != "writing",
            };
            pillButton(ui_, "cleanup/report", bx, cy + 4.f, repSpec);
            bx += pillWidth(ui_, repSpec) + 10.f;

            const PillSpec clrSpec{.text = "Clear", .variant = PillVariant::Text, .zoomHover = true};
            pillButton(ui_, "cleanup/clear", bx, cy + 4.f, clrSpec);
        }
    }
    y += spaceCardH + 20.f;

    auto drawItemRow = [&](const CleanupItem *it, float ry, float itemH, bool isBlocked) {
        const bool isDone = it->state == "done";
        const float tx = x + 18.f;
        const PillSpec runSpec{
            .text = isBlocked ? (it->elevated ? "Clean anyway (sudo)" : "Clean anyway")
                              : (it->elevated ? "Clean (sudo)" : "Clean"),
            .icon = "terminal",
            .variant = PillVariant::Tonal,
            .zoomHover = true,
            .enabled = !isDone && !it->command.empty(),
        };
        const PillSpec doneSpec{
            .text = isDone ? "Done" : "Mark done",
            .icon = isDone ? "check_circle" : "check",
            .variant = PillVariant::Text,
            .zoomHover = true,
        };
        const float runW = pillWidth(ui_, runSpec);
        const float doneW = pillWidth(ui_, doneSpec);
        const float btnsW = runW + 8.f + doneW;
        const float textW = std::max(120.f, w - 36.f - btnsW - 12.f);

        std::string titleLine = it->title + "  ·  " + DiskCleanup::formatSize(it->bytes);
        if (it->risk == "caution") titleLine += "  ·  Caution";
        if (it->elevated) titleLine += "  ·  Admin";
        label(ui_, elided(ui_, titleLine, type::bodyMedium, textW),
              {tx, ry + 10.f, textW, 22.f}, type::bodyMedium,
              isDone ? P.colorOnSurfaceVariant : P.colorOnSurface);

        const auto descLines = wrap(ui_, it->description, type::bodySmall, textW, 2);
        lines(ui_, descLines, tx, ry + 44.f, 16.f, type::bodySmall, P.colorOnSurfaceVariant);

        if (isBlocked) {
            label(ui_, elided(ui_, "Warning: " + it->blocked, type::labelSmall, textW),
                  {tx, ry + 76.f, textW, 16.f}, type::labelSmall, P.errorColor);
            label(ui_, elided(ui_, "$ " + it->command, type::labelSmall, textW),
                  {tx, ry + 94.f, textW, 16.f}, type::labelSmall, P.colorOnSurfaceVariant);
        } else {
            label(ui_, elided(ui_, "$ " + it->command, type::labelSmall, textW),
                  {tx, ry + 78.f, textW, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
        }

        float rx = x + w - 14.f - doneW;
        pillButton(ui_, "cleanup/done/" + it->id, rx, ry + (itemH - 36.f) * 0.5f, doneSpec);
        rx -= runW + 8.f;
        pillButton(ui_, "cleanup/run/" + it->id, rx, ry + (itemH - 36.f) * 0.5f, runSpec);
    };

    // ── Findings (non-blocked) grouped by category ──
    std::vector<const CleanupItem *> safeItems, blockedItems;
    for (const auto &it : c.items) {
        if (it.blocked.empty()) safeItems.push_back(&it);
        else blockedItems.push_back(&it);
    }

    if (!safeItems.empty()) {
        section("cleanup_findings", "Findings", x, y, w);
        struct CatGroup {
            std::string name;
            int64_t total = 0;
            std::vector<const CleanupItem *> items;
        };
        std::map<std::string, CatGroup> byCat;
        for (const auto *it : safeItems) {
            auto &g = byCat[it->category];
            g.name = it->category;
            g.items.push_back(it);
            if (it->state != "done") g.total += it->bytes;
        }
        std::vector<CatGroup> groups;
        groups.reserve(byCat.size());
        for (auto &[_, g] : byCat) groups.push_back(std::move(g));
        std::sort(groups.begin(), groups.end(), [](const CatGroup &a, const CatGroup &b) {
            if (a.total != b.total) return a.total > b.total;
            return a.name < b.name;
        });

        for (const auto &g : groups) {
            glyph(ui_, categoryIcon(g.name), x + 14.f, y + 14.f, 18.f, P.primary);
            label(ui_, g.name, {x + 32.f, y, std::max(0.f, w - 140.f), 28.f}, type::titleSmall, P.colorOnSurface);
            if (g.total > 0) {
                label(ui_, DiskCleanup::formatSize(g.total), {x + w - 120.f, y, 116.f, 28.f},
                      type::bodySmall.tnum(), P.colorOnSurfaceVariant, Align::Right);
            }
            y += 32.f;

            const float itemH = 104.f;
            card({x, y, w, float(g.items.size()) * itemH + 8.f});
            float ry = y + 4.f;
            for (size_t i = 0; i < g.items.size(); ++i) {
                if (i > 0) fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
                drawItemRow(g.items[i], ry, itemH, false);
                ry += itemH;
            }
            y += float(g.items.size()) * itemH + 18.f;
        }
    }

    // ── Blocked (Needs review) warning section ──
    if (!blockedItems.empty()) {
        glyph(ui_, "warning", x + 14.f, y + 16.f, 20.f, P.errorColor);
        label(ui_, "Blocked — review before cleaning", {x + 34.f, y, std::max(0.f, w - 38.f), 32.f},
              type::titleMedium, P.errorColor);
        y += 34.f;
        label(ui_, "These commands were flagged by the safety check. Review each command carefully; you can still run it with \"Clean anyway\".",
              {x + 4.f, y, w - 8.f, 22.f}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 28.f;

        const float itemH = 118.f;
        card({x, y, w, float(blockedItems.size()) * itemH + 8.f});
        float ry = y + 4.f;
        for (size_t i = 0; i < blockedItems.size(); ++i) {
            if (i > 0) fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
            drawItemRow(blockedItems[i], ry, itemH, true);
            ry += itemH;
        }
        y += float(blockedItems.size()) * itemH + 18.f;
    }

    // ── Report card ──
    if (!c.reportText.empty()) {
        label(ui_, "Cleanup report", {x + 4.f, y, w - 140.f, 28.f}, type::titleMedium, P.primary);
        if (c.reportTime > 0) {
            label(ui_, formatAgo(c.reportTime), {x + w - 136.f, y, 132.f, 28.f},
                  type::bodySmall, P.colorOnSurfaceVariant, Align::Right);
        }
        y += 32.f;
        const auto repLines = wrap(ui_, c.reportText, type::bodySmall, w - 36.f, 40);
        const float repH = std::max(72.f, float(repLines.size()) * 18.f + 28.f);
        card({x, y, w, repH});
        lines(ui_, repLines, x + 18.f, y + 26.f, 18.f, type::bodySmall, P.colorOnSurface);
        y += repH + 20.f;
    }
}

}  // namespace settings
