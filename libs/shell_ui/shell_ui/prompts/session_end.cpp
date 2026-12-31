#include "shell_ui/prompts/session_end.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "util/icons.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kPad = 28, kSection = 20, kRowH = 52, kTile = 112;
constexpr int kMaxRows = 6;
constexpr Font kTitle{24, 700}, kBody{14, 400}, kName{14, 500}, kSmall{12, 400}, kTileFont{13, 600};
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d, kLeft = 0xff51, kRight = 0xff53, kTab = 0xff09,
                   kBackTab = 0xfe20, kSpace = 0x20;

struct MenuAction {
    const char *cmd, *name, *icon;
};
constexpr MenuAction kMenu[] = {{"switch", "Switch user", "group"}, {"logout", "Log out", "logout"}, {"restart", "Restart", "restart_alt"}, {"shutdown", "Shut down", "power_settings_new"}};

std::string verb(const std::string &a) { return a == "restart" ? "Restart" : a == "shutdown" ? "Shut down" : "Log out"; }
std::string lower(std::string v) { if (!v.empty()) v[0] = char(std::tolower((unsigned char)v[0])); return v; }
std::string progressive(const std::string &a) { return a == "restart" ? "Restarting" : a == "shutdown" ? "Shutting down" : "Logging out"; }
std::string actionIcon(const std::string &a) { return a == "restart" ? "restart_alt" : a == "shutdown" ? "power_settings_new" : "logout"; }

std::string statusText(const SessionRow &r) {
    if (r.hung && r.status != "closed") return "Not responding";
    if (r.status == "closing") return "Closing…";
    if (r.status == "closed") return "Closed";
    if (r.status == "prompting") return "Waiting for you";
    if (r.status == "failed") return "Didn't close";
    return "";
}
std::string statusGlyph(const SessionRow &r) {
    if (r.hung && r.status != "closed") return "error";
    if (r.status == "closing") return "progress_activity";
    if (r.status == "closed") return "check_circle";
    if (r.status == "prompting") return "warning";
    if (r.status == "failed") return "error";
    return "";
}
SkColor4f sk(Rgba c) { return {c.r, c.g, c.b, c.a}; }
}  // namespace

SessionEndContent::SessionEndContent(const Host &host, Gpu &gpu, std::function<void(const std::string &)> onAction)
    : onAction_(std::move(onAction)), icons_(host, gpu, [](const std::string &key) { return iface::iconPathOwn(key); }) {}

void SessionEndContent::setView(SessionView v) {
    if (v.phase != v_.phase) {
        menuIndex_ = -1;
        if (seenView_) fadeArmed_ = true;
    }
    seenView_ = true;
    v_ = std::move(v);
}

// "Switch user" comes first, where there is a login screen to go to.
int SessionEndContent::menuCount() const { return int(std::size(kMenu)) - (v_.canSwitch ? 0 : 1); }

float SessionEndContent::width(float screenW) const { return std::min(560.f, screenW - 64); }

std::vector<std::pair<std::string, std::string>> SessionEndContent::buttons() const {
    const std::string V = verb(v_.action);
    const bool apps = !v_.rows.empty();
    // No Cancel: the close button in the corner (and Escape) is it. "now" sits at the left edge.
    if (v_.phase == "confirm") {
        std::vector<std::pair<std::string, std::string>> b;
        if (apps) b.push_back({"now", V + " now"});
        b.push_back({"confirm", V});
        return b;
    }
    if (v_.phase == "closing") return {{"now", V + " now"}};
    if (v_.phase == "blocked") return {{"now", V + " anyway"}, {"retry", "Try again"}};
    return {};
}

float SessionEndContent::draw(Ui &ui, float W) {
    const Palette &P = ui.pal();
    const float inner = W - 2 * kPad;
    const bool menu = v_.phase == "menu";
    const std::string V = verb(v_.action);
    int closed = 0, hung = 0;
    for (const SessionRow &r : v_.rows) {
        closed += r.status == "closed";
        hung += r.hung && r.status != "closed";
    }
    const int total = int(v_.rows.size());

    std::string title, subtitle;
    if (menu) {
        title = "Power";
        subtitle = "Press the power button again to shut down.";
    } else if (v_.phase == "confirm") {
        title = V + "?";
        const std::string when = progressive(v_.action) + " automatically in " + std::to_string(v_.countdown) + " s.";
        subtitle = total == 0 ? "No apps are open. " + when
                              : (total == 1 ? std::string("1 open app") : std::to_string(total) + " open apps") + " will be asked to close. " + when;
    } else if (v_.phase == "closing") {
        title = "Closing apps…";
        subtitle = "Closed " + std::to_string(closed) + " of " + std::to_string(total);
    } else if (v_.phase == "blocked") {
        title = hung ? (hung == 1 ? "An app is not responding" : "Some apps are not responding") : "Some apps didn't close";
        subtitle = "Unsaved work in them may be lost if you " + lower(V) + " anyway. Cancel to deal with them first.";
    } else {
        title = progressive(v_.action) + "…";
    }
    // A hung app holds the session while closing: say so straight away.
    if (v_.phase == "closing" && hung)
        subtitle += hung == 1 ? ". One app is not responding: cancel to deal with it, or " + lower(V) + " now." : ". Some apps are not responding.";

    // Layout.
    float y = kPad;
    const float topTop = y;
    if (!menu) y += 88 + kSection;
    const auto tl = wrap(ui, title, kTitle, inner - 80, 2);
    const float titleTop = y;
    y += float(tl.size()) * lineHeight(ui, kTitle) + 6;
    const auto sl = subtitle.empty() ? std::vector<std::string>{} : wrap(ui, subtitle, kBody, inner, 4);
    const float subTop = y;
    y += float(sl.size()) * lineHeight(ui, kBody);
    float upTop = 0;
    std::vector<std::string> ul;
    if (v_.uploads > 0 && !menu) {
        ul = wrap(ui, "Google Drive is still uploading " + std::to_string(v_.uploads) + (v_.uploads == 1 ? " file" : " files") +
                          ". What doesn't finish now goes up the next time you log in.",
                  kSmall, inner - 28, 3);
        y += 10;
        upTop = y;
        y += float(ul.size()) * lineHeight(ui, kSmall);
    }
    float tilesTop = 0, listTop = 0;
    if (menu) {
        y += kSection + 4;
        tilesTop = y;
        y += kTile;
    } else if (total > 0) {
        y += kSection;
        listTop = y;
        view_ = kRowH * float(std::min(kMaxRows, total)) + 8;
        y += view_;
    }
    const auto btns = buttons();
    const float btnTop = y + kSection + 4;
    const float H = btns.empty() ? y + kPad : btnTop + 32 + kPad;

    // Paint.
    if (!state.revealing) rect(ui, {0, 0, W, H}, radius(), P.surfaceContainer, 1, P.outlineVariant);
    if (fadeArmed_) {
        fadeArmed_ = false;
        phaseAlpha_ = Anim(0.f);
        phaseAlpha_.set(1.f, ui.theme().curve("quick"), true, ui.now());
    }
    const float contentAlpha = phaseAlpha_.at(ui.now());
    if (phaseAlpha_.moving(ui.now())) ui.wake();
    SkCanvas *cv = ui.canvas();
    const bool layered = cv && contentAlpha < 0.999f;
    if (layered) cv->saveLayerAlpha(nullptr, uint8_t(std::clamp(contentAlpha, 0.f, 1.f) * 255.f));
    if (v_.phase != "ending") {
        const Box cb{W - 12 - 36, 12, 36, 36};
        Layer cl;
        cl.zoomHover = true;
        stateLayer(ui, "cancel", cb, 18, P.colorOnSurface, cl);
        glyph(ui, "close", cb.cx(), cb.cy(), 22, P.colorOnSurfaceVariant);
    }
    if (menu) {  // the other corner: lock instead
        const Box lb{12, 12, 36, 36};
        Layer ll;
        ll.zoomHover = true;
        stateLayer(ui, "lock", lb, 18, P.colorOnSurface, ll);
        glyph(ui, "lock", lb.cx(), lb.cy(), 22, P.colorOnSurfaceVariant);
    }
    if (!menu) {
        const float cx = W / 2, cy = topTop + 44, r = 41;
        float frac = v_.phase == "confirm" ? (v_.confirmSeconds > 0 ? float(v_.countdown) / float(v_.confirmSeconds) : 0)
                                           : (total > 0 ? float(closed) / float(total) : 1.f);
        frac = std::clamp(frac, 0.f, 1.f);
        if (SkCanvas *cv = ui.canvas()) {
            SkPaint p;
            p.setAntiAlias(true);
            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(4);
            p.setStrokeCap(SkPaint::kRound_Cap);
            p.setColor4f(sk(P.surfaceVariant));
            cv->drawCircle(cx, cy, r, p);
            if (frac > 0) {
                p.setColor4f(sk(hung && v_.phase != "confirm" ? P.errorColor : P.primary));
                cv->drawArc(SkRect::MakeLTRB(cx - r, cy - r, cx + r, cy + r), -90, 360 * frac, false, p);
            }
        }
        const bool err = v_.action == "shutdown";
        circle(ui, cx, cy, 32, err ? P.errorColor : P.primaryContainer);
        glyph(ui, actionIcon(v_.action), cx, cy, 32, err ? P.colorOnError : P.colorOnPrimaryContainer);
    }
    for (size_t i = 0; i < tl.size(); ++i)
        text(ui, tl[i], W / 2, titleTop + float(i) * lineHeight(ui, kTitle) + lineHeight(ui, kTitle) * 0.8f, kTitle, P.colorOnSurface, Align::Center);
    for (size_t i = 0; i < sl.size(); ++i)
        text(ui, sl[i], W / 2, subTop + float(i) * lineHeight(ui, kBody) + lineHeight(ui, kBody) * 0.8f, kBody, P.colorOnSurfaceVariant, Align::Center);
    if (!ul.empty()) {
        float tw = 0;
        for (auto &l : ul) tw = std::max(tw, textWidth(ui, l, kSmall));
        const float x0 = W / 2 - (tw + 26) / 2;
        glyph(ui, "cloud_upload", x0 + 9, upTop + lineHeight(ui, kSmall) * 0.5f, 18, P.primary);
        for (size_t i = 0; i < ul.size(); ++i)
            text(ui, ul[i], x0 + 26, upTop + float(i) * lineHeight(ui, kSmall) + lineHeight(ui, kSmall) * 0.8f, kSmall, P.colorOnSurfaceVariant);
    }

    if (menu) {
        const int n = menuCount();
        const MenuAction *const tiles = std::end(kMenu) - n;
        const float gap = std::clamp((inner - float(n) * kTile) / float(n - 1), 0.f, 16.f);
        const float tileW = std::min(kTile, inner / float(n)), rowW = float(n) * tileW + float(n - 1) * gap;
        for (int i = 0; i < n; ++i) {
            const Box t{W / 2 - rowW / 2 + float(i) * (tileW + gap), tilesTop, tileW, kTile};
            const std::string id = std::string("tile/") + tiles[i].cmd;
            const bool sel = i == menuIndex_;
            Layer tl;
            tl.zoomHover = true;
            tl.keyboardFocus = sel;
            stateLayer(ui, id, t, radiusLg, P.colorOnSurface, tl);
            const bool err = std::string(tiles[i].cmd) == "shutdown";
            circle(ui, t.cx(), t.y + 40, 32, err ? P.errorColor : P.primaryContainer);
            glyph(ui, tiles[i].icon, t.cx(), t.y + 40, 30, err ? P.colorOnError : P.colorOnPrimaryContainer);
            text(ui, tiles[i].name, t.cx(), t.y + 96, kTileFont, P.colorOnSurface, Align::Center);
        }
    } else if (total > 0) {
        const Box lb{kPad, listTop, inner, view_};
        fill(ui, lb, 16, P.surfaceContainerLow);
        const float content = kRowH * float(total);
        const float maxScroll = std::max(0.f, content - (view_ - 8));
        scroll_ = std::clamp(scroll_, 0.f, maxScroll);
        ui.hit("list", lb, 16, kWheel);
        icons_.frame(6);
        {
            const Box view = lb.inset(4);
            Ui::Scope scope(ui, view, view.x, view.y - scroll_);
            const int first = std::max(0, int(scroll_ / kRowH));
            const int last = std::min(total, int((scroll_ + view.h) / kRowH) + 1);
            for (int i = first; i < last; ++i) {
                const SessionRow &r = v_.rows[size_t(i)];
                const float ry = float(i) * kRowH, mid = ry + kRowH / 2;
                const bool done = r.status == "closed";
                const SkRect ir = SkRect::MakeXYWH(12, mid - 16, 32, 32);
                AppIcons::Fx fx;
                fx.opacity = done ? 0.45f : 1.f;
                if (!icons_.draw(ui, r.icon.empty() ? "application-x-executable" : r.icon, ir, fx)) ui.wake();
                if (r.hung && !done) {  // the exclamation: it can't answer
                    circle(ui, ir.right() - 2, ir.bottom() - 2, 9, P.surfaceContainerLow);
                    circle(ui, ir.right() - 2, ir.bottom() - 2, 7.5f, P.errorColor);
                    glyph(ui, "priority_high", ir.right() - 2, ir.bottom() - 2, 12, P.colorOnError, 1, 700);
                }
                const std::string st = statusText(r), sg = statusGlyph(r);
                const float statusW = st.empty() ? 0 : textWidth(ui, st, kSmall) + 32;
                const float nx = 56, nw = view.w - nx - statusW - 16;
                const Rgba nameC = done ? P.colorOnSurfaceVariant : P.colorOnSurface;
                if (r.windows > 1) {
                    text(ui, elided(ui, r.name, kName, nw), nx, mid - 3, kName, nameC);
                    text(ui, std::to_string(r.windows) + " windows", nx, mid + 14, kSmall, P.colorOnSurfaceVariant);
                } else {
                    text(ui, elided(ui, r.name, kName, nw), nx, midBaseline(ui, kName, ry, kRowH), kName, nameC);
                }
                if (!st.empty()) {
                    const bool bad = r.hung || r.status == "failed" || r.status == "prompting";
                    const Rgba c = done ? P.primary : bad ? P.errorColor : P.colorOnSurfaceVariant;
                    const float gx = view.w - 12 - 10;
                    if (sg == "progress_activity") {
                        if (SkCanvas *cv = ui.canvas()) {
                            cv->save();
                            cv->translate(gx, mid);
                            cv->rotate(float(ui.now() % 1000) * 0.36f);
                            glyph(ui, sg, 0, 0, 20, c);
                            cv->restore();
                            ui.wake();
                        }
                    } else {
                        glyph(ui, sg, gx, mid, 20, c);
                    }
                    text(ui, st, gx - 18, midBaseline(ui, kSmall, ry, kRowH), kSmall, c, Align::Right);
                }
            }
        }
        if (maxScroll > 0) {
            const float trackH = lb.h - 16, thumbH = std::max(24.f, trackH * (view_ - 8) / content);
            const float thumbY = lb.y + 8 + (trackH - thumbH) * (scroll_ / maxScroll);
            fill(ui, {lb.right() - 6, thumbY, 3, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
        }
    }

    float bx = W - kPad;
    for (size_t i = btns.size(); i-- > 0;) {
        PillSpec p;
        p.text = btns[i].second;
        p.zoomHover = true;
        if (btns[i].first == "now") {  // at the left edge; the error colour once apps failed to close
            const bool blocked = v_.phase == "blocked";
            p.variant = blocked ? PillVariant::Filled : PillVariant::Tonal;
            p.destructive = blocked;
            pillButton(ui, "btn/now", kPad, btnTop, p);
            continue;
        }
        p.variant = i + 1 == btns.size() ? PillVariant::Filled : PillVariant::Tonal;
        p.destructive = i + 1 == btns.size() && v_.action == "shutdown";
        const float bw = pillWidth(ui, p);
        bx -= bw;
        pillButton(ui, "btn/" + btns[i].first, bx, btnTop, p);
        bx -= 8;
    }
    if (layered) cv->restore();
    return H;
}

void SessionEndContent::fire(std::string a) {
    if (!onAction_) return;
    auto cb = onAction_;
    cb(a);
}

void SessionEndContent::click(const Event &e) {
    std::string rest;
    if (e.is("cancel")) return fire("cancel");
    if (e.is("lock")) return fire("lock");
    if (e.under("tile/", &rest)) return fire(rest);
    if (e.under("btn/", &rest)) return fire(rest);
}

void SessionEndContent::key(uint32_t sym, uint32_t) {
    if (sym == kEscape) return fire("cancel");
    if (v_.phase == "menu") {
        if (sym == 'l' || sym == 'L') return fire("lock");  // Super+L too
        const int n = menuCount();
        if (sym == kLeft || sym == kBackTab) menuIndex_ = menuIndex_ <= 0 ? n - 1 : menuIndex_ - 1;
        else if (sym == kRight || sym == kTab) menuIndex_ = (menuIndex_ + 1) % n;
        else if ((sym == kReturn || sym == kEnter || sym == kSpace) && menuIndex_ >= 0) fire((std::end(kMenu) - n)[menuIndex_].cmd);
        return;
    }
    if ((sym == kReturn || sym == kEnter) && v_.phase == "confirm") fire("confirm");
}

CardWords SessionEndContent::words() const {
    const std::string V = verb(v_.action);
    const int total = int(v_.rows.size());
    int closed = 0, hung = 0;
    for (const SessionRow &r : v_.rows) closed += r.status == "closed", hung += r.hung && r.status != "closed";
    CardWords w;
    if (v_.phase == "menu") {
        const int n = menuCount();
        w.what = "Power menu";
        w.once = "Right and left choose, L locks the screen, the power button again shuts down";
        if (menuIndex_ >= 0 && menuIndex_ < n) w.at = std::string((std::end(kMenu) - n)[menuIndex_].name) + ", " + std::to_string(menuIndex_ + 1) + " of " + std::to_string(n);
    } else if (v_.phase == "confirm") {
        w.what = V + "?";
        if (total) w.what += (total == 1 ? std::string(" 1 open app") : " " + std::to_string(total) + " open apps") + " will be asked to close";
        w.once = "It goes on by itself in " + std::to_string(v_.countdown) + " seconds. Enter: " + V + ". Escape: cancel";
    } else if (v_.phase == "closing") {
        w.what = "Closing apps", w.note = "Closed " + std::to_string(closed) + " of " + std::to_string(total);
        w.once = "Escape: cancel";
    } else if (v_.phase == "blocked") {
        w.what = hung ? (hung == 1 ? "An app is not responding" : "Some apps are not responding") : "Some apps didn't close";
        for (const SessionRow &r : v_.rows)
            if (r.status != "closed") w.what += ". " + r.name;
        w.once = "Escape: cancel, and deal with them";
    } else {
        w.what = progressive(v_.action);
    }
    return w;
}

bool SessionEndContent::axis(double dy) {
    if (state.wheel != "list" || v_.rows.empty()) return false;
    const float maxScroll = std::max(0.f, kRowH * float(v_.rows.size()) - (view_ - 8));
    if (maxScroll <= 0) return false;
    scroll_ = std::clamp(scroll_ + float(dy), 0.f, maxScroll);
    return true;
}

}  // namespace stillwater::ui
