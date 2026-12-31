// Settings > Apps & accounts > Screen capture: who may capture the screen (the plugin's
// glue/cast_pick_glue.cpp, over myshell-wm.sock):
//   GET_CAPTURE                        -> EVENT:CAPTURE {"portal","apps","shares","capturing"}
//   SET_CAPTURE_APPS add|remove <path> a program that may capture at any time; adding one
//                                      asks the person on the compositor's own card first
//   STOP_SHARING                       ends every share picked in the share picker
// Apps share the screen through the portal, one picked window or screen at a time; this page
// shows what is shared now and the few programs (OBS, grim) trusted with all of it.
#include "app.hpp"
#include "command_link.hpp"
#include "pointer_prefs.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <sys/socket.h>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;

namespace {
// One request, its EVENT:CAPTURE answer ("" if the compositor didn't answer in time).
std::string askCapture(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return "";
    std::string got;
    if (sendLine(fd, line + "\n")) {
        char buf[4096];
        for (int i = 0; i < 64; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find("EVENT:CAPTURE ");
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
            if (got.find("CAPTURE_ERROR ") != std::string::npos && got.find('\n') != std::string::npos) break;
        }
    }
    ::close(fd);
    return got;
}
}  // namespace

App::CaptureState App::parseCaptureState(const std::string &got) {
    CaptureState c;
    if (const size_t e = got.find("CAPTURE_ERROR "); e != std::string::npos) c.error = got.substr(e + 14, got.find('\n', e) - e - 14);
    const size_t at = got.find("EVENT:CAPTURE ");
    if (at == std::string::npos) return c;
    const size_t end = got.find('\n', at);
    const auto root = stillwater::json::parse(std::string_view(got).substr(at + 14, end == std::string::npos ? std::string::npos : end - at - 14));
    if (!root.isObject()) return c;
    c.reached = true;
    c.portal = root.str("portal");
    if (const auto *a = root.get("apps"); a && a->isArray())
        for (const auto &v : a->a)
            if (v.kind == stillwater::json::Value::String) c.apps.push_back(v.s);
    if (const auto *a = root.get("shares"); a && a->isArray())
        for (const auto &v : a->a)
            if (v.isObject()) c.shares.push_back(v.str("what"));
    if (const auto *a = root.get("controlling"); a && a->isArray())
        for (const auto &v : a->a)
            if (v.kind == stillwater::json::Value::String) c.controlling.push_back(v.s);
    if (const auto *a = root.get("capturing"); a && a->isArray())
        for (const auto &v : a->a)
            if (v.isObject()) c.capturing.push_back(!v.str("app").empty() ? v.str("app") : v.str("exe"));
    return c;
}

void App::refreshCapture() {
    auto c = parseCaptureState(askCapture("GET_CAPTURE"));
    c.error.clear();
    if (c != capture_) {
        capture_ = std::move(c);
        dirty_ = true;
    }
}

bool App::captureEvent(const Event &e) {
    std::string tail;
    if (e.is("capture/cmd/portal")) {
        openTerminal("sudo dnf install xdg-desktop-portal-wlr");
        return true;
    }
    if (e.is("capture/add")) {
        const std::string path = captureEdit_.text;
        if (path.empty()) return true;
        // The compositor asks the person on its own card; its answer shows with the next refresh.
        auto c = parseCaptureState(askCapture("SET_CAPTURE_APPS add " + path));
        if (c.error == "not-a-program") captureNote_ = "No program at " + path + " (give the full path of an executable file).";
        else if (c.error == "bad-path") captureNote_ = "Give the program's full path, starting with /.";
        else if (c.error == "locked") captureNote_ = "The list is encrypted and still locked: sign in with your password, or run stillwater-storage unlock.";
        else if (!c.error.empty()) captureNote_ = "The compositor didn't take it (" + c.error + ").";
        else if (c.reached && std::find(c.apps.begin(), c.apps.end(), path) != c.apps.end()) {
            captureNote_.clear();
            captureEdit_.clear(monoMs());
            focus(0);
        } else {
            captureNote_ = "Answer on the card that opened: the program is listed here once you allow it.";
            captureEdit_.clear(monoMs());
            focus(0);
        }
        if (c.reached) c.error.clear(), capture_ = std::move(c);
    } else if (e.under("capture/remove/", &tail)) {
        auto c = parseCaptureState(askCapture("SET_CAPTURE_APPS remove " + tail));
        if (c.reached) c.error.clear(), capture_ = std::move(c);
    } else if (e.is("capture/stop")) {
        auto c = parseCaptureState(askCapture("STOP_SHARING"));
        if (c.reached) c.error.clear(), capture_ = std::move(c);
    } else if (e.is("capture/path") || e.is("capture/path/clear")) {
        // the field (focus: onButton)
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

void App::capturePage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &c = capture_;
    const float rowH = 56.f;
    auto paragraph = [&](const std::string &text) {
        const auto ls = wrap(ui_, text, type::bodyMedium, w - 8, 6);
        return lines(ui_, ls, x + 4, y + 2, 20, type::bodyMedium, P.colorOnSurfaceVariant) + 12;
    };

    // ── Sharing ──
    section("capture", "Screen sharing", x, y, w);
    y = paragraph("When an app wants to see your screen (a video call, a browser tab), Stillwater asks you what it may see: one window or one "
                  "screen. Nothing else is shared, and the privacy indicator in the bar shows while it is. An app that wants to control the "
                  "pointer and keyboard too (remote support) asks for that each time, on its own card.");
    {
        struct StateRow { std::string title, sub, cmd, cmdId; };
        std::vector<StateRow> rows;
        if (!c.reached) rows.push_back({"The compositor didn't answer", "Settings reads this from the running session", "", ""});
        else if (c.portal.empty())
            rows.push_back({"xdg-desktop-portal-wlr isn't installed", "Apps can't share the screen until it is.",
                            "sudo dnf install xdg-desktop-portal-wlr", "capture/cmd/portal"});
        for (const auto &s : c.shares) rows.push_back({"Sharing " + s, "Picked in the share picker", "", ""});
        for (const auto &a : c.controlling) rows.push_back({a + " controls the pointer and keyboard", "Allowed until it ends or you stop it", "", ""});
        for (const auto &a : c.capturing) rows.push_back({a + " is capturing the screen", "Now", "", ""});
        if (rows.empty()) rows.push_back({"Nothing is shared now", "An app asks the next time it wants your screen", "", ""});
        float totalH = 8.f;
        for (const auto &r : rows) totalH += rowH + (r.cmd.empty() ? 0.f : 22.f);
        card({x, y, w, totalH});
        float ry = y + 4;
        for (size_t i = 0; i < rows.size(); ++i) {
            listRow(ui_, "capture/state/" + std::to_string(i), {x + 4, ry, w - 8, rowH},
                    {.icon = c.shares.empty() && c.capturing.empty() && c.controlling.empty() ? "screen_share" : "screen_record", .text = rows[i].title,
                     .supportingText = rows[i].sub, .flags = kNoHover});
            if (!rows[i].cmd.empty()) commandLink(ui_, rows[i].cmdId, x + 48.f, ry + rowH - 4.f, w - 64.f, rows[i].cmd);
            ry += rowH + (rows[i].cmd.empty() ? 0.f : 22.f);
        }
        y += totalH + 12;
    }
    if (!c.shares.empty() || !c.controlling.empty()) {
        const PillSpec stop{.text = c.controlling.empty() ? "Stop sharing" : c.shares.empty() ? "Stop remote control" : "Stop sharing and control", .icon = "stop_screen_share", .variant = PillVariant::Tonal, .zoomHover = true};
        pillButton(ui_, "capture/stop", x + w - pillWidth(ui_, stop), y, stop);
        y += 48;
    }

    // ── Programs trusted with the whole screen ──
    section("capture_tools", "Programs that capture any time", x, y, w);
    y = paragraph("Recording and screenshot tools that capture without asking (OBS, grim). Only programs listed here can; the shell's own "
                  "screenshots and recordings don't need to be.");
    if (c.apps.empty()) {
        card({x, y, w, rowH + 8});
        listRow(ui_, "capture/none", {x + 4, y + 4, w - 8, rowH},
                {.icon = "verified_user", .text = "None", .supportingText = "No program captures the screen without asking", .flags = kNoHover});
        y += rowH + 8 + 12;
    } else {
        const PillSpec del{.text = "", .icon = "close", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        card({x, y, w, rowH * float(c.apps.size()) + 8});
        float ry = y + 4;
        for (const auto &app : c.apps) {
            const size_t slash = app.find_last_of('/');
            listRow(ui_, "capture/row/" + app, {x + 4, ry, w - 8, rowH},
                    {.icon = "screen_record", .text = slash == std::string::npos ? app : app.substr(slash + 1), .supportingText = app,
                     .trailingWidth = pillWidth(ui_, del) + 12, .flags = kNoHover});
            pillButton(ui_, "capture/remove/" + app, x + w - 16 - pillWidth(ui_, del), ry + rowH / 2 - 16, del);
            ui_.tip("capture/remove/" + app, "Stop letting it capture");
            ry += rowH;
        }
        y += rowH * float(c.apps.size()) + 8 + 12;
    }
    // Add one: its full path; the compositor asks on its own card.
    const float pad = 16.f, btnW = 88.f;
    card({x, y, w, captureNote_.empty() ? 70.f : 94.f});
    captureBox_ = {x + pad, y + pad, w - 2 * pad - btnW - 8, 38};
    searchField(ui_, "capture/path", captureBox_, captureEdit_, {.placeholder = "/usr/bin/obs", .focused = focus_ == 14});
    if (focus_ == 14) preedit(captureBox_, captureEdit_, false);
    const PillSpec add{.text = "Allow", .icon = "add", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !captureEdit_.text.empty()};
    pillButton(ui_, "capture/add", x + w - pad - btnW, y + pad + 3, add);
    if (!captureNote_.empty()) {
        glyph(ui_, "info", x + pad + 4, y + 62, 14, P.colorOnSurfaceVariant);
        label(ui_, captureNote_, {x + pad + 22, y + 58, w - 2 * pad - 22, 20}, type::bodySmall, P.colorOnSurfaceVariant);
    }
    y += (captureNote_.empty() ? 70.f : 94.f) + 16;
}

}  // namespace settings
