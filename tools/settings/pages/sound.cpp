// System > Sound (pages/sound.cpp): PipeWire/PulseAudio volume, devices and
// per-app streams (via UiService), plus Audio focus (PlayerManager.conf) and
// Notification & system sounds (via myshell-settingsd).
#include "app.hpp"
#include "plugins/preview.hpp"
#include "services/apps.hpp"
#include "util/icons.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace settings {
using namespace kit;

namespace {

constexpr float kCardPad = 16.f;

std::string shortName(std::string n) {
    const size_t at = n.find("HD Audio ");
    if (at != std::string::npos) n.erase(0, at + 9);
    return n;
}

const char *deviceGlyph(const std::string &kind) {
    if (kind == "headphones") return "headphones";
    if (kind == "laptop") return "computer_sound";
    if (kind == "hdmi") return "tv";
    if (kind == "mic") return "mic";
    return "speaker";
}

std::vector<uint32_t> streamIndices(const std::string &id) {
    std::vector<uint32_t> out;
    if (id.empty() || id[0] != 's') return out;
    size_t p = 1;
    while (p < id.size()) {
        const size_t comma = id.find(',', p);
        const std::string part = id.substr(p, comma == std::string::npos ? comma : comma - p);
        if (!part.empty()) out.push_back(uint32_t(std::strtoul(part.c_str(), nullptr, 10)));
        if (comma == std::string::npos) break;
        p = comma + 1;
    }
    return out;
}

struct ToneOption {
    const char *id;
    const char *label;
};

constexpr ToneOption kNotificationTones[] = {
    {"message-new-instant", "Instant message"},
    {"message", "Message"},
    {"bell", "Bell"},
    {"complete", "Complete"},
    {"dialog-information", "Info"},
    {"window-attention", "Attention"},
};

}  // namespace

std::string askWmLine(const std::string &cmd, const std::string &eventPrefix, int timeoutMs = 400);  // assign_workspaces.cpp

void App::spatialAsk(const std::string &line) {
    if (!wsApps_) wsApps_ = std::make_unique<stillwater::svc::Apps>();  // names and icons
    else wsApps_->poll();
    const stillwater::json::Value v = stillwater::json::parse(askWmLine(line, "EVENT:SPATIAL_INFO "));
    SpatialState s;
    if (v.isObject()) {
        auto yes = [](const stillwater::json::Value &o, const char *k) { const auto *b = o.get(k); return b && b->b; };
        s.there = true, s.speakers = yes(v, "speakers"), s.headphones = yes(v, "headphones"), s.installed = yes(v, "installed");
        s.onHeadphones = yes(v, "onHeadphones"), s.follows = yes(v, "follows"), s.fault = v.str("fault");
        s.engine = v.str("engine"), s.engineNow = v.str("engineNow"), s.engineNote = v.str("engineNote");
        if (const auto *apps = v.get("apps"))
            for (const auto &a : apps->a) s.apps.push_back({a.str("id"), a.str("name"), a.str("note"), yes(a, "out"), yes(a, "playing")});
    }
    if (s != spatial_) spatial_ = std::move(s), dirty_ = true;
}

void App::soundWindows(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const SpatialState &s = spatial_;
    section("sound_windows", "Sound follows windows", x, y, w);
    const bool can = s.there && s.installed && !readOnly_, any = can && (s.speakers || s.headphones), live = can && s.follows;
    const std::string missing = !s.there ? "Needs the Stillwater session" : !s.installed ? "stillwater-spatial isn't installed" : "";
    constexpr float kRow = 62.f;
    card({x, y, w, 8.f + 2.f * kRow + 1.f});
    float ry = y + 4.f;
    auto output = [&](const std::string &id, const char *icon, const char *title, const std::string &desc, bool on, bool inUse) {
        const Box slot = listRow(ui_, id, {x + 4.f, ry, w - 8.f, kRow},
                                 {.icon = icon, .text = title, .supportingText = !missing.empty() ? missing : inUse ? desc + " \u00b7 In use now" : desc, .zoomHover = true, .enabled = can, .trailingWidth = 64.f});
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, on, can, false);
        ry += kRow;
    };
    auto divider = [&](float yy) { fill(ui_, {x + kCardPad, yy, w - 2.f * kCardPad, 1.f}, 0, fade(P.outlineVariant, 0.55f)); };
    output("sound/spatial/speakers", "speaker", "On speakers", "Each app is heard from its window's side of the screen", s.speakers, s.there && !s.onHeadphones);
    divider(ry), ry += 1.f;
    output("sound/spatial/headphones", "headphones", "On headphones",
           !s.fault.empty() ? "Can't be done: " + s.fault : "The same, as if from a screen a metre away", s.headphones, s.onHeadphones);
    y = ry + 4.f + 16.f;
    if (any) soundEngines(x, y, w);
    if (!live && std::none_of(s.apps.begin(), s.apps.end(), [](const SpatialApp &a) { return a.out; })) return;

    label(ui_, live ? "Apps" : "Apps left out", {x + 4.f, y, w - 8.f, 28.f}, type::titleSmall, P.colorOnSurfaceVariant);
    y += 32.f;
    if (s.apps.empty()) {
        card({x, y, w, 68.f});
        listRow(ui_, "sound/spatial/none", {x + 4.f, y + 4.f, w - 8.f, 60.f},
                {.icon = "music_note", .text = "Nothing is playing", .supportingText = "An app that plays can be left out here, or on its media card", .flags = kNoHover});
        y += 84.f;
        return;
    }
    const auto catalog = wsApps_ ? wsApps_->get() : nullptr;
    card({x, y, w, 8.f + float(s.apps.size()) * 63.f - 1.f});
    float ay = y + 4.f;
    int budget = 8;
    for (size_t i = 0; i < s.apps.size(); ++i) {
        const SpatialApp &a = s.apps[i];
        if (i) divider(ay), ay += 1.f;
        const auto *entry = catalog && !a.id.empty() ? catalog->findLoose(a.id) : nullptr;
        const sk_sp<SkImage> img = a.id.empty() ? nullptr : appIcon(stillwater::iface::iconPathFor(a.id), budget);
        const bool choice = !a.id.empty();  // no window, no app to remember it by
        const std::string id = "sound/spatial/app/" + (choice ? a.id : "?" + std::to_string(i));
        const std::string note = a.out ? (a.playing ? "Left out: it plays as it is" : "Left out \u00b7 Not playing") : !a.note.empty() ? a.note : "Follows its window";
        const Box as = listRow(ui_, id, {x + 4.f, ay, w - 8.f, 62.f},
                               {.icon = img ? "" : "music_note", .image = img, .text = entry ? entry->name : a.name, .supportingText = note, .zoomHover = choice,
                                .enabled = !readOnly_, .trailingWidth = choice ? 64.f : 0.f, .flags = choice ? uint32_t(kClick) : uint32_t(kNoHover)});
        if (choice) toggleSwitch(ui_, id + "/sw", as.x, as.cy() - kSwitchH / 2.f, !a.out, !readOnly_, false);
        ay += 62.f;
    }
    y = ay + 4.f + 16.f;
}

// What does it: a package (docs/plugins.md "Spatial sound engines"), and under the list the page the one in use draws, with its settings.
void App::soundEngines(float x, float &y, float w) {
    namespace pl = stillwater::plugins;
    const auto &P = ui_.pal();
    const SpatialState &s = spatial_;
    pkgRefresh(false);
    std::vector<const pl::Package *> all;
    for (const auto &p : pkgs_)
        if (pl::hasSpatial(p.manifest)) all.push_back(&p);
    std::stable_partition(all.begin(), all.end(), [](const auto *p) { return p->manifest.id == "dev.stillwater.spatial"; });
    label(ui_, "Sound engine", {x + 4.f, y, w - 8.f, 28.f}, type::titleSmall, P.colorOnSurfaceVariant);
    y += 32.f;
    if (all.empty()) {
        card({x, y, w, 68.f});
        listRow(ui_, "sound/spatial/noengine", {x + 4.f, y + 4.f, w - 8.f, 60.f},
                {.icon = "graphic_eq", .text = "No engine is installed", .supportingText = "Sounds are only moved between the two speakers", .flags = kNoHover});
        y += 84.f;
        return;
    }
    constexpr float kEngine = 84.f;
    card({x, y, w, 8.f + kEngine * float(all.size())});
    float ry = y + 4.f;
    const pl::Package *now = nullptr;
    for (const auto *p : all) {
        const std::string &id = p->manifest.id;
        const bool chosen = s.engine == id, on = pkgEnabled_.enabled(id) && p->error.empty();
        if (chosen && on) now = p;
        const PillSpec pill{.text = chosen && on ? "In use" : on ? "Use" : "Use...", .variant = chosen && on ? PillVariant::Tonal : PillVariant::Filled, .compact = true, .enabled = !(chosen && on) && !readOnly_};
        const float pw = pillWidth(ui_, pill);
        const Box in{x + 4.f, ry + 4.f, w - 8.f, kEngine - 8.f};
        const Box slot = listRow(ui_, "sound/spatial/engine/row/" + id, in, {.leftPadding = pl::preview::kRowLead, .trailingWidth = pw, .flags = uint32_t(kClick)});
        pl::preview::tile(ui_, pl::preview::rowSquare(in), p->manifest, p->dir, on ? 1.f : 0.5f);
        const std::string note = !p->error.empty() ? "Can't be used: " + p->error : chosen && !s.engineNote.empty() ? "Not in use: " + s.engineNote : !on ? "Turned off" : "";
        const float tx = in.x + pl::preview::kRowLead, tw = std::max(60.f, slot.right() - pw - 12.f - tx), ty = in.cy() - (note.empty() ? 21.f : 30.f);
        label(ui_, p->manifest.name, {tx, ty, tw, 22.f}, type::titleSmall, P.colorOnSurface);
        label(ui_, p->manifest.description, {tx, ty + 22.f, tw, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
        if (!note.empty()) label(ui_, note, {tx, ty + 41.f, tw, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
        pillButton(ui_, chosen && on ? "sound/spatial/engine/inuse" : "sound/spatial/engine/use/" + id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2.f, pill);
        ry += kEngine;
    }
    y = ry + 4.f + 16.f;
    if (!now) return;
    if (!now->manifest.spatialPage.empty() && plugUi(*now, now->manifest.spatialPage, x, y, w)) return void(y += 16.f);
    if (now->manifest.settings.empty()) return;
    if (!now->manifest.spatialPage.empty()) {
        label(ui_, "The page this engine draws here didn't load. These are its settings.", {x + 4.f, y - 4.f, w - 8.f, 22.f}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 24.f;
    }
    pkgSettings(*now, x, y, w);
}

void App::sound(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const auto &a = status_.audio;
    const auto &snd = settingsd_.sound();
    const auto &tm = settingsd_.timers();

    auto drawDivider = [&](float yy) {
        fill(ui_, {x + kCardPad, yy, w - 2.f * kCardPad, 1.f}, 0, fade(p.outlineVariant, 0.55f));
    };

    auto drawLevel = [&](const std::string &id, const std::string &title, const std::string &sub,
                         const char *icon, const char *offIcon, int value, bool muted, int maxLevel, float yy) {
        const float ix = x + kCardPad;
        const float iw = w - 2.f * kCardPad;
        text(ui_, title, ix, yy + 22.f, type::bodyLarge, p.colorOnSurface);
        if (!sub.empty()) {
            label(ui_, sub, {ix + 110.f, yy + 6.f, iw - 110.f, 20.f}, type::bodySmall, p.colorOnSurfaceVariant, Align::Right);
        }
        const float rowY = yy + 32.f;
        IconButtonSpec m;
        m.icon = muted ? offIcon : icon;
        m.size = 36;
        m.iconSize = 20;
        m.variant = Variant::Tonal;
        m.zoomHover = true;
        m.swapIcon = true;
        m.tip = muted ? "Unmute" : "Mute";
        m.enabled = !readOnly_;
        iconButton(ui_, "sound/mute/" + id, ix, rowY, m);

        const std::string sid = "sound/slider/" + id;
        const bool dragging = soundDragId_ == id;
        const int shown = dragging ? soundDragValue_ : value;
        LevelSliderSpec sl;
        sl.range = {0.f, float(maxLevel), 1.f, float(shown)};
        sl.boostFrom = maxLevel > 100 ? 100.f : -1.f;
        sl.enabled = !muted && !readOnly_;
        sl.ringColor = p.windowCard;
        sl.scaleMarks = maxLevel > 100 ? std::vector<float>{0.f, 50.f, 100.f, 150.f}
                                       : std::vector<float>{0.f, 50.f, 100.f};
        sl.scaleUnit = "%";
        levelSlider(ui_, sid, {ix + 44.f, rowY + 1.f, iw - 44.f - 52.f, 34.f}, sl);

        const bool boosting = shown > 100 && !muted;
        const float bt = ui_.ease(sid + "#num", boosting ? 1.f : 0.f, "fade");
        const std::string pct = muted ? "Muted" : (std::to_string(shown) + "%");
        text(ui_, pct, ix + iw, midBaseline(ui_, type::bodyMedium, rowY, 36.f),
             boosting ? type::bodyMedium.bold(600) : type::bodyMedium,
             muted ? p.colorOnSurfaceVariant : mix(p.colorOnSurfaceVariant, p.tertiary, bt), Align::Right);
    };

    // ── Volume & devices ──
    section("sound", "Volume & devices", x, y, w);
    if (!a.present) {
        card({x, y, w, 72.f});
        listRow(ui_, "sound/unavailable", {x + 4.f, y + 4.f, w - 8.f, 64.f}, {
            .icon = "volume_off",
            .text = "Audio server unavailable",
            .supportingText = "Start PipeWire (pipewire-pulse) to adjust volume and devices",
            .flags = kNoHover,
        });
        y += 88.f;
    } else {
        constexpr float kLevelH = 92.f;
        const float volCardH = kLevelH + (a.hasInput ? 1.f + kLevelH : 0.f) + 8.f;
        card({x, y, w, volCardH});
        float ry = y + 4.f;
        drawLevel("out", "Output", shortName(a.outName), "volume_up", "volume_off", a.outVolume, a.outMuted, 150, ry);
        ry += kLevelH;
        if (a.hasInput) {
            drawDivider(ry);
            ry += 1.f;
            drawLevel("in", "Microphone", shortName(a.inName), "mic", "mic_off", a.inVolume, a.inMuted, 100, ry);
        }
        y += volCardH + 16.f;

        if (!a.sinks.empty()) {
            label(ui_, "Output devices", {x + 4.f, y, w - 8.f, 28.f}, type::titleSmall, p.colorOnSurfaceVariant);
            y += 32.f;
            const float dh = 52.f * float(a.sinks.size()) + 8.f;
            card({x, y, w, dh});
            float dy = y + 4.f;
            for (size_t i = 0; i < a.sinks.size(); ++i) {
                const auto &d = a.sinks[i];
                if (i > 0) drawDivider(dy);
                listRow(ui_, "sound/sink/" + d.name, {x + 4.f, dy, w - 8.f, 52.f}, {
                    .icon = deviceGlyph(d.kind),
                    .text = shortName(d.description.empty() ? d.name : d.description),
                    .trailingIcon = d.isDefault ? "check" : "",
                    .zoomHover = true,
                    .enabled = !readOnly_,
                });
                dy += 52.f;
            }
            y += dh + 16.f;
        }

        if (!a.sources.empty()) {
            label(ui_, "Input devices", {x + 4.f, y, w - 8.f, 28.f}, type::titleSmall, p.colorOnSurfaceVariant);
            y += 32.f;
            const float dh = 52.f * float(a.sources.size()) + 8.f;
            card({x, y, w, dh});
            float dy = y + 4.f;
            for (size_t i = 0; i < a.sources.size(); ++i) {
                const auto &d = a.sources[i];
                if (i > 0) drawDivider(dy);
                listRow(ui_, "sound/source/" + d.name, {x + 4.f, dy, w - 8.f, 52.f}, {
                    .icon = "mic",
                    .text = shortName(d.description.empty() ? d.name : d.description),
                    .trailingIcon = d.isDefault ? "check" : "",
                    .zoomHover = true,
                    .enabled = !readOnly_,
                });
                dy += 52.f;
            }
            y += dh + 16.f;
        }
    }

    soundWindows(x, y, w);

    // ── Audio focus ──
    section("audio_focus", "Audio focus", x, y, w);
    {
        const auto *af = tm.setting("audioFocus");
        const bool focusOn = af && af->current ? *af->current != 0 : true;
        const bool focusEnabled = tm.connected && !readOnly_;
        const TimerSlot focusSlot = timerSlot(tm, "audioFocus");
        const PillSpec tBtn{
            .text = focusSlot.active ? focusSlot.badgeText : "Timer",
            .icon = "schedule",
            .variant = focusSlot.active ? PillVariant::Tonal : PillVariant::Outlined,
            .compact = true,
            .zoomHover = true,
            .enabled = focusSlot.available,
        };
        const float tw = pillWidth(ui_, tBtn);

        card({x, y, w, 132.f});
        const Box swSlot = listRow(ui_, "sound/audioFocus", {x + 4.f, y + 4.f, w - 8.f, 62.f}, {
            .icon = "headphones",
            .text = "Audio focus",
            .supportingText = tm.connected ? "A player that starts pauses the others"
                                           : "Requires myshell-settingsd (not connected)",
            .zoomHover = true,
            .enabled = focusEnabled,
            .trailingWidth = 64.f,
        });
        toggleSwitch(ui_, "sound/audioFocus/sw", swSlot.x, swSlot.cy() - kSwitchH / 2.f, focusOn, focusEnabled, false);

        drawDivider(y + 66.f);
        const Box tmSlot = listRow(ui_, "sound/audioFocus/tmRow", {x + 4.f, y + 68.f, w - 8.f, 60.f}, {
            .icon = "schedule",
            .text = "Temporary change",
            .supportingText = focusSlot.active ? focusSlot.note : "Pause or enable audio focus for a scheduled interval",
            .trailingWidth = tw,
            .flags = kNoHover,
        });
        pillButton(ui_, "timer/audioFocus", tmSlot.x, tmSlot.cy() - pillHeight(tBtn) / 2.f, tBtn);
        ui_.tip("timer/audioFocus", focusSlot.note);
        y += 148.f;
    }

    // ── Notification & system sounds ──
    section("notification_sounds", "Notification & system sounds", x, y, w);
    {
        const bool canEdit = snd.connected && !readOnly_;
        const TimerSlot notifSlot = timerSlot(tm, "notificationSounds");
        const PillSpec tBtn{
            .text = notifSlot.active ? notifSlot.badgeText : "Timer",
            .icon = "schedule",
            .variant = notifSlot.active ? PillVariant::Tonal : PillVariant::Outlined,
            .compact = true,
            .zoomHover = true,
            .enabled = notifSlot.available,
        };
        const float tw = pillWidth(ui_, tBtn);

        std::vector<std::pair<std::string, ChipSpec>> toneChips;
        toneChips.reserve(std::size(kNotificationTones));
        for (const auto &t : kNotificationTones) {
            toneChips.push_back({t.id, ChipSpec{
                .text = t.label,
                .checkable = true,
                .selected = snd.notificationSound == t.id,
                .zoomHover = true,
                .enabled = canEdit && snd.notificationSounds && snd.enabled,
            }});
        }
        const float chipsH = chipRows(ui_, "sound/notifTone/", toneChips, x + kCardPad, 0.f, w - 2.f * kCardPad, false);
        const float toneBlockH = 44.f + chipsH + 12.f;
        const float cardH = 62.f + 1.f + 60.f + 1.f + toneBlockH + 8.f;

        card({x, y, w, cardH});
        float cy = y + 4.f;
        const Box nsSlot = listRow(ui_, "sound/notifSounds", {x + 4.f, cy, w - 8.f, 62.f}, {
            .icon = "notifications_active",
            .text = "Notification sounds",
            .supportingText = snd.connected ? "Play a sound when a notification arrives"
                                            : "Requires myshell-settingsd (not connected)",
            .zoomHover = true,
            .enabled = canEdit,
            .trailingWidth = 64.f,
        });
        toggleSwitch(ui_, "sound/notifSounds/sw", nsSlot.x, nsSlot.cy() - kSwitchH / 2.f, snd.notificationSounds, canEdit, false);
        cy += 62.f;

        drawDivider(cy);
        cy += 1.f;
        const Box tmSlot = listRow(ui_, "sound/notifSounds/tmRow", {x + 4.f, cy, w - 8.f, 60.f}, {
            .icon = "schedule",
            .text = "Temporary change",
            .supportingText = notifSlot.active ? notifSlot.note : "Silence or enable notification sounds for a scheduled interval",
            .trailingWidth = tw,
            .flags = kNoHover,
        });
        pillButton(ui_, "timer/notificationSounds", tmSlot.x, tmSlot.cy() - pillHeight(tBtn) / 2.f, tBtn);
        ui_.tip("timer/notificationSounds", notifSlot.note);
        cy += 60.f;

        drawDivider(cy);
        cy += 1.f;
        text(ui_, "Notification tone", x + kCardPad, cy + 26.f, type::bodyLarge, p.colorOnSurface);
        const PillSpec testNotif{
            .text = "Test",
            .icon = "play_arrow",
            .variant = PillVariant::Tonal,
            .compact = true,
            .zoomHover = true,
            .enabled = snd.connected && snd.enabled && snd.notificationSounds,
        };
        const float testW = pillWidth(ui_, testNotif);
        pillButton(ui_, "sound/test/notif", x + w - kCardPad - testW, cy + 8.f, testNotif);
        chipRows(ui_, "sound/notifTone/", toneChips, x + kCardPad, cy + 44.f, w - 2.f * kCardPad, true);
        y += cardH + 16.f;

        // System event sounds & volume feedback
        card({x, y, w, 134.f});
        float sy = y + 4.f;
        const Box evSlot = listRow(ui_, "sound/eventSounds", {x + 4.f, sy, w - 8.f, 62.f}, {
            .icon = "music_note",
            .text = "System event sounds",
            .supportingText = snd.theme.empty() ? "Play sounds for system events" : "Sound theme: " + snd.theme,
            .zoomHover = true,
            .enabled = canEdit,
            .trailingWidth = 64.f,
        });
        toggleSwitch(ui_, "sound/eventSounds/sw", evSlot.x, evSlot.cy() - kSwitchH / 2.f, snd.enabled, canEdit, false);
        sy += 62.f;

        drawDivider(sy);
        sy += 1.f;
        const PillSpec testVol{
            .text = "Test",
            .icon = "play_arrow",
            .variant = PillVariant::Text,
            .compact = true,
            .zoomHover = true,
            .enabled = snd.connected && snd.enabled && snd.volumeFeedback,
        };
        const float tvW = pillWidth(ui_, testVol);
        const Box vfSlot = listRow(ui_, "sound/volumeFeedback", {x + 4.f, sy, w - 8.f, 62.f}, {
            .icon = "volume_up",
            .text = "Volume change sound",
            .supportingText = "Play a click when adjusting volume",
            .zoomHover = true,
            .enabled = canEdit && snd.enabled,
            .trailingWidth = tvW + 72.f,
        });
        pillButton(ui_, "sound/test/volume", vfSlot.x, vfSlot.cy() - pillHeight(testVol) / 2.f, testVol);
        toggleSwitch(ui_, "sound/volumeFeedback/sw", x + w - kCardPad - kSwitchW, vfSlot.cy() - kSwitchH / 2.f,
                     snd.volumeFeedback, canEdit && snd.enabled, false);
        y += 150.f;
    }

    // ── App volumes ── (at the bottom so adding/removing streams doesn't shift settings above)
    section("app_volumes", "App volumes", x, y, w);
    struct StreamGroup {
        std::string key, id, title;
        int volume = 0;
        bool muted = true;
    };
    std::vector<StreamGroup> groups;
    for (const auto &s : a.streams) {
        const std::string key = !s.scope.empty() ? s.scope
                              : s.pid ? "pid:" + std::to_string(s.pid)
                              : "i:" + std::to_string(s.index);
        auto g = std::find_if(groups.begin(), groups.end(), [&](const StreamGroup &o) { return o.key == key; });
        if (g == groups.end()) {
            groups.push_back({key, "s" + std::to_string(s.index), s.app.empty() ? s.title : s.app, s.volume, s.muted});
            continue;
        }
        g->id += "," + std::to_string(s.index);
        g->volume = std::max(g->volume, s.volume);
        g->muted = g->muted && s.muted;
    }
    if (groups.empty()) {
        card({x, y, w, 68.f});
        listRow(ui_, "sound/streams/empty", {x + 4.f, y + 4.f, w - 8.f, 60.f}, {
            .icon = "music_note",
            .text = "No apps playing audio",
            .supportingText = "Per-app volume controls appear here while an app plays sound",
            .flags = kNoHover,
        });
        y += 84.f;
    } else {
        constexpr float kStreamH = 92.f;
        const float sh = kStreamH * float(groups.size()) + float(groups.size() - 1) + 8.f;
        card({x, y, w, sh});
        float sy = y + 4.f;
        for (size_t i = 0; i < groups.size(); ++i) {
            const auto &g = groups[i];
            if (i > 0) {
                drawDivider(sy);
                sy += 1.f;
            }
            drawLevel(g.id, g.title.empty() ? "App" : g.title, "", "volume_up", "volume_off", g.volume, g.muted, 150, sy);
            sy += kStreamH;
        }
        y += sh + 16.f;
    }
}

bool App::soundSlider(const Event &e, bool commit) {
    std::string tail;
    if (!e.under("sound/slider/", &tail) || tail.find("/tick/") != std::string::npos) return false;
    if (readOnly_) return true;
    const SliderRange r{0.f, tail == "in" ? 100.f : 150.f, 1.f, 0.f};
    const int v = int(std::lround(sliderValue(e, r)));
    if (commit) {
        soundDragId_.clear();
    } else {
        soundDragId_ = tail;
        soundDragValue_ = v;
    }
    if (tail == "out") send({Command::OutVolume, {}, {}, double(v), false});
    else if (tail == "in") send({Command::InVolume, {}, {}, double(v), false});
    else if (tail.rfind("s", 0) == 0) {
        for (uint32_t idx : streamIndices(tail))
            send({Command::StreamVolume, std::to_string(idx), {}, double(v), false});
    }
    return true;
}

bool App::soundEvent(const Event &e) {
    std::string tail;
    if (!e.under("sound/", &tail)) return false;

    auto roBlock = [&] {
        if (!readOnly_) return false;
        notify({Notice::Info, "Read-only mode: no system setting was changed."});
        return true;
    };

    if (tail.rfind("slider/", 0) == 0) {
        const size_t tk = tail.find("/tick/");
        if (tk == std::string::npos) return false;
        if (roBlock()) return true;
        const std::string id = tail.substr(7, tk - 7);
        const int v = std::clamp(std::atoi(tail.substr(tk + 6).c_str()), 0, id == "in" ? 100 : 150);
        if (id == "out") send({Command::OutVolume, {}, {}, double(v), false});
        else if (id == "in") send({Command::InVolume, {}, {}, double(v), false});
        else if (id.rfind("s", 0) == 0) {
            for (uint32_t idx : streamIndices(id))
                send({Command::StreamVolume, std::to_string(idx), {}, double(v), false});
        }
        return true;
    }
    if (tail.rfind("mute/", 0) == 0) {
        if (roBlock()) return true;
        const std::string id = tail.substr(5);
        const auto &a = status_.audio;
        if (id == "out") send({Command::OutMute, {}, {}, 0, !a.outMuted});
        else if (id == "in") send({Command::InMute, {}, {}, 0, !a.inMuted});
        else if (id.rfind("s", 0) == 0) {
            const auto indices = streamIndices(id);
            bool allMuted = !indices.empty();
            for (const auto &s : a.streams)
                if (std::find(indices.begin(), indices.end(), s.index) != indices.end()) allMuted = allMuted && s.muted;
            for (uint32_t idx : indices) send({Command::StreamMute, std::to_string(idx), {}, 0, !allMuted});
        }
        return true;
    }
    if (tail.rfind("sink/", 0) == 0) {
        if (roBlock()) return true;
        send({Command::DefaultSink, tail.substr(5), {}, 0, false});
        return true;
    }
    if (tail.rfind("source/", 0) == 0) {
        if (roBlock()) return true;
        send({Command::DefaultSource, tail.substr(7), {}, 0, false});
        return true;
    }
    if (tail.rfind("spatial/speakers", 0) == 0 || tail.rfind("spatial/headphones", 0) == 0) {
        const bool phones = tail[8] == 'h';
        if (!roBlock()) spatialAsk(std::string("SET_SPATIAL ") + (phones ? "headphones " : "speakers ") + ((phones ? spatial_.headphones : spatial_.speakers) ? "0" : "1"));
        return true;
    }
    if (e.under("sound/spatial/engine/row/", &tail)) return navigate("plugins/" + tail), true;
    if (e.under("sound/spatial/engine/use/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p || !p->error.empty() || roBlock()) return true;
        spatialAsk("SET_SPATIAL engine " + tail);
        if (!pkgEnabled_.enabled(tail)) {  // what it is given is asked first; allowed, it is in use
            pkgConsent_ = tail, pkgDetail_.clear();
            navigate("plugins");
        }
        return true;
    }
    if (tail.rfind("spatial/app/", 0) == 0) {
        std::string id = tail.substr(12);
        if (id.size() > 3 && id.compare(id.size() - 3, 3, "/sw") == 0) id.resize(id.size() - 3);
        for (const SpatialApp &a : spatial_.apps)
            if (a.id == id && !id.empty()) return roBlock() || (spatialAsk(std::string("SPATIAL_APP ") + (a.out ? "1 " : "0 ") + id), true);
        return true;
    }
    if (tail == "audioFocus" || tail == "audioFocus/sw") {
        if (roBlock()) return true;
        const auto *af = settingsd_.timers().setting("audioFocus");
        const bool cur = af && af->current ? *af->current != 0 : true;
        if (!settingsd_.set("playermgr", "audioFocusEnabled", cur ? "false" : "true", "Audio focus"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    if (tail == "notifSounds" || tail == "notifSounds/sw") {
        if (roBlock()) return true;
        const bool cur = settingsd_.sound().notificationSounds;
        if (!settingsd_.set("telemetry", "Sounds/notifications", cur ? "false" : "true", "Notification sounds"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    if (tail == "eventSounds" || tail == "eventSounds/sw") {
        if (roBlock()) return true;
        const bool cur = settingsd_.sound().enabled;
        if (!settingsd_.set("telemetry", "Sounds/enabled", cur ? "false" : "true", "System event sounds"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    if (tail == "volumeFeedback" || tail == "volumeFeedback/sw") {
        if (roBlock()) return true;
        const bool cur = settingsd_.sound().volumeFeedback;
        if (!settingsd_.set("telemetry", "Sounds/volumeFeedback", cur ? "false" : "true", "Volume change sound"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    if (tail.rfind("notifTone/", 0) == 0) {
        if (roBlock()) return true;
        const std::string tone = tail.substr(10);
        if (!settingsd_.set("telemetry", "Sounds/notificationSound", tone, "Notification tone")) {
            notify({Notice::Error, "The settings daemon is not running"});
        } else {
            settingsd_.soundDo("play " + tone, "Notification tone");
        }
        return true;
    }
    if (tail == "test/notif") {
        const std::string &tone = settingsd_.sound().notificationSound;
        if (!settingsd_.soundDo("play " + (tone.empty() ? std::string("message-new-instant") : tone), "Notification sound"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    if (tail == "test/volume") {
        if (!settingsd_.soundDo("play audio-volume-change", "Volume sound"))
            notify({Notice::Error, "The settings daemon is not running"});
        return true;
    }
    return false;
}

}  // namespace settings
