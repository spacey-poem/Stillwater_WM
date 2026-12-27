// The item page's "Owner and permissions" card: who owns it, its group, when it was last opened,
// and its mode as a grid of chips (owner / group / everyone x read / write / run; a folder's are
// read / change / enter). The details pane only lists these; here they change:
//
//   ┌ Owner and permissions                         rw-r--r--  644 ┐
//   │ (person) akhil (you) · group akhil                            │
//   │          Last opened 20 Dec 2026, 10:15                       │
//   │            Read   Write   Run                                 │
//   │ You        [x]    [x]     [ ]                                 │
//   │ Group      [x]    [ ]     [ ]                                 │
//   │ Everyone   [x]    [ ]     [ ]                                 │
//   │ [Change with sudo] [Reset]   [Make it mine]                   │
//   └───────────────────────────────────────────────────────────────┘
//
// Yours: a chip changes the mode at once (chmod). Someone else's (root's): the chips gather a new
// mode, and "Change with sudo" types `sudo chmod` into the page's terminal, where the password is
// asked; "Make it mine" types `sudo chown`. The card reads the file again when that command ends.
#include "app.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;

namespace {
std::string shellQuote(const std::string &s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

std::string modeString(uint32_t m, bool dir) {
    std::string s(9, '-');
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i)
        if (m & (0400u >> i)) s[size_t(i)] = rwx[i];
    if (m & 04000) s[2] = (m & 0100) ? 's' : 'S';
    if (m & 02000) s[5] = (m & 010) ? 's' : 'S';
    if (m & 01000) s[8] = (m & 01) ? 't' : 'T';
    (void)dir;
    return s;
}

std::string octal(uint32_t m) {
    char b[8];
    std::snprintf(b, sizeof b, (m & 07000) ? "%04o" : "%03o", m & 07777);
    return b;
}
}  // namespace

float App::pagePermsCard(const std::string &path, const Details::Info &info, float x, float y, float w, bool live, bool canEdit) {
    if (!info.haveMode || path.empty() || path[0] != '/') return 0.f;
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f;

    if (live && pagePermPath_ != path) {  // another item: nothing pending
        pagePermPath_ = path;
        pagePermPending_ = -1;
    }
    const bool mine = info.uid == ::getuid();
    const uint32_t cur = info.mode;
    const uint32_t shown = (live && pagePermPending_ >= 0) ? uint32_t(pagePermPending_) : cur;
    const bool pending = live && pagePermPending_ >= 0 && uint32_t(pagePermPending_) != cur;
    if (live) {
        pagePermMine_ = mine;
        pagePermMode_ = cur;
        pagePermDir_ = info.isDir;
    }

    const float rowH = 38.f, gridTop = 24.f + 50.f + 8.f + 24.f;
    const float h = cp + gridTop + 3.f * rowH + (canEdit && (!mine || pending) ? 48.f : 0.f) + cp - 6.f;
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, "Owner and permissions", x + cp, card.y + cp + 12.f, type::titleSmall, P.colorOnSurface);
    text(ui_, modeString(shown, info.isDir) + "  " + octal(shown), x + w - cp, card.y + cp + 12.f, type::bodySmall,
         pending ? P.primary : muted, Align::Right);

    // Who, and when it was last opened
    float cy = card.y + cp + 24.f;
    glyph(ui_, info.uid == 0 ? "shield_person" : "person", x + cp + 12.f, cy + 22.f, 22, P.primary);
    std::string who = info.user + (mine ? " (you)" : info.uid == 0 ? " (the system)" : "");
    if (!info.group.empty() && info.group != info.user) who += "  ·  group " + info.group;
    text(ui_, elided(ui_, who, type::bodyMedium, inner - 40.f), x + cp + 36.f, cy + 18.f, type::bodyMedium, P.colorOnSurface);
    if (!info.accessed.empty())
        text(ui_, elided(ui_, "Last opened " + info.accessed, type::bodySmall, inner - 40.f), x + cp + 36.f, cy + 37.f, type::bodySmall, muted);
    cy += 50.f + 8.f;

    // The grid
    const char *cols[3] = {"Read", info.isDir ? "Change" : "Write", info.isDir ? "Enter" : "Run"};
    const char *rows[3] = {mine ? "You" : "Owner", "Group", "Everyone"};
    const float labelW = 96.f, colW = std::max(64.f, std::min(110.f, (inner - labelW) / 3.f));
    for (int c = 0; c < 3; ++c)
        text(ui_, cols[c], x + cp + labelW + colW * float(c) + 16.f, cy + 14.f, type::labelMedium, muted, Align::Center);
    cy += 24.f;
    const std::string pre = live ? "" : "peek/";
    for (int r = 0; r < 3; ++r) {
        text(ui_, rows[r], x + cp, cy + rowH / 2.f + 5.f, type::bodyMedium, P.colorOnSurface);
        for (int c = 0; c < 3; ++c) {
            const uint32_t bit = 0400u >> (r * 3 + c);
            const bool on = (shown & bit) != 0;
            const Box cell{x + cp + labelW + colW * float(c), cy + 4.f, 32.f, 30.f};
            const std::string id = pre + "page/perm/" + std::to_string(r * 3 + c);
            if (live && canEdit) {
                stateLayer(ui_, id, cell, 10.f, P.colorOnSurface, {.zoomHover = false});
                ui_.tip(id, std::string(on ? "Take away: " : "Allow: ") + rows[r] + " — " + cols[c]);
            }
            const bool changed = ((shown ^ cur) & bit) != 0;
            if (on) fill(ui_, cell.inset(3.f, 2.f), 8.f, changed ? P.tertiary : P.primary);
            else stroke(ui_, cell.inset(3.f, 2.f), 8.f, 1.5f, changed ? P.tertiary : fade(P.outline, 0.7f));
            if (on) glyph(ui_, "check", cell.cx(), cell.cy(), 18, changed ? P.colorOnTertiary : P.colorOnPrimary);
        }
        cy += rowH;
    }

    // Someone else's: what the chips gathered goes through sudo in the terminal
    if (canEdit && (!mine || pending)) {
        float bx = x + cp;
        const float by = cy + 10.f;
        if (pending) {
            bx += pillButton(ui_, pre + "page/perm/apply", bx, by, {.text = "Change with sudo", .icon = "terminal", .enabled = live}) + 8.f;
            bx += pillButton(ui_, pre + "page/perm/reset", bx, by, {.text = "Reset", .variant = PillVariant::Text, .enabled = live}) + 8.f;
        }
        if (!mine)
            pillButton(ui_, pre + "page/perm/own", bx, by, {.text = "Make it mine", .icon = "person", .variant = PillVariant::Tonal, .enabled = live});
    }
    return h;
}

bool App::pagePermsButton(const kit::Event &e) {
    if (e.kind != Event::Click || !e.under("page/perm/")) return false;
    const std::string path = pagePermPath_;
    if (path.empty()) return true;
    std::string tail;
    if (e.under("page/perm/", &tail) && !tail.empty() && tail[0] >= '0' && tail[0] <= '8' && tail.size() == 1) {
        const uint32_t bit = 0400u >> (tail[0] - '0');
        const uint32_t base = pagePermPending_ >= 0 ? uint32_t(pagePermPending_) : pagePermMode_;
        const uint32_t next = base ^ bit;
        if (pagePermMine_) {
            if (::chmod(path.c_str(), next) != 0) toastError(std::string("Couldn’t change its permissions: ") + std::strerror(errno));
            pagePermPending_ = -1;
            details_.invalidate();
        } else {
            pagePermPending_ = next == pagePermMode_ ? -1 : int(next);
        }
    } else if (e.is("page/perm/reset")) {
        pagePermPending_ = -1;
    } else if (e.is("page/perm/apply") && pagePermPending_ >= 0) {
        pageTermRun("sudo chmod " + octal(uint32_t(pagePermPending_)) + " -- " + shellQuote(path));
        pagePermPending_ = -1;
    } else if (e.is("page/perm/own")) {
        pageTermRun("sudo chown \"$(id -un)\":\"$(id -gn)\" -- " + shellQuote(path));
    }
    dirty_ = true;
    return true;
}

}  // namespace files
