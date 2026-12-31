// The notifications drawn by the plugin with Skia: the shell's
// NotificationCard.qml, NotificationBanners.qml and NotificationsPopout.qml.
//
//   card     app icon, name and time, ×; the image (44 px) beside the summary
//            (two lines) and the body (as plain text, NotificationBody.qml's
//            markup stripped); the app's actions as pills. A click on the card
//            runs the app's default action (or marks it read).
//   banners  a stack of cards, top middle, each its own canvas: a card slides
//            down out of its slot, stays the banner time (paused while the
//            pointer is on it; a critical one stays until dismissed), slides
//            back up; the ones below move up. More than the maximum wait.
//   center   the list as a hero out of the bell button: header (Mark all
//            read, Clear all), a scrolling list of cards, "No notifications".
//
// The list is services/notify_store.hpp's; this asks what to do with it
// through NotifyAction and the glue (ui/notify_glue.cpp) carries it out.
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/notify_store.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/base/popout_keys.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

// What a click asked of the list.
struct NotifyAction {
    enum Kind { Activate, Invoke, Remove, Dismiss, MarkAll, ClearAll, Close, Dnd } kind = Activate;
    uint32_t id = 0;
    std::string key;  // Invoke: the action's key
};

// What a card shows of one notification.
struct NoteCard {
    uint32_t id = 0;
    std::string app, summary, body, time, imageFile, iconFile;
    int urgency = 1;
    bool hasDefault = false;
    std::vector<svc::NoteAction> actions;  // without "default"
};

NoteCard makeCard(const svc::NoteItem &it, const std::string &iconFile);

// Decoded pictures, once: a notification's image (square, 88 px) by file.
class NotifyImages {
public:
    sk_sp<SkImage> get(const std::string &file);

private:
    std::map<std::string, sk_sp<SkImage>> cache_;
};

// The card's height at `width` (logical px); maxBody 0: the whole body.
float cardHeight(kit::Ui &ui, NotifyImages &img, const NoteCard &c, float width, int maxBody);
// Draws it at (x, y) in the scope; ids are `id + "/card" | "/x" | "/a<n>"`. Returns the height.
float drawCard(kit::Ui &ui, NotifyImages &img, const std::string &id, float x, float y, float width, const NoteCard &c, int maxBody,
               Rgba fill);
// What an event on a card's id asks (None: not a card's).
bool cardAction(const kit::Event &e, const NoteCard &c, NotifyAction &out);

struct NotifyConfig : PopoutFrame {
    float reservedTop = 0;    // the privacy pill's bottom: banners stay under it
    bool dnd = false;         // do not disturb: the center's switch
    bool operator==(const NotifyConfig &) const = default;
};

class NotifyBanners {
public:
    NotifyBanners(const Host &host, Gpu &gpu);
    ~NotifyBanners();
    void setHandler(std::function<void(const NotifyAction &)> h) { handler_ = std::move(h); }

    // A card for `c`: new, or (replaced) refreshed if still up.
    void show(const NoteCard &c, bool replaced, int timeoutMs, bool persistent, const svc::NotifySettings &s);
    // The notification is gone from the list: its card goes.
    void withdraw(uint32_t id);
    void update(const NotifyConfig &cfg, const svc::NotifySettings &s);
    void closeAll();
    bool any() const { return !cards_.empty(); }

    void pointer(double x, double y);
    // True when the press or release is a card's.
    bool button(uint32_t button, bool pressed);
    bool timer(ms_handle t);
    bool settled(ms_handle) { return false; }
    bool owns(ms_handle node) const;
    void paint(ms_handle node, const ms_canvas_target &t);

private:
    struct Card {
        NoteCard note;
        ms_handle canvas = 0;
        kit::Ui ui;
        float h = 0, y = 0;
        uint64_t shownAt = 0;
        int timeoutMs = 0;
        bool persistent = false, leaving = false, hovered = false;
        uint64_t leftAt = 0;
    };
    Card *at(double x, double y);
    float measure(const NoteCard &c);
    void layout(bool animate);
    void leave(Card &c);
    void promote();
    void damage(Card &c);
    void destroy(Card &c);
    void makeCanvas(Card &c);

    const Host &host_;
    Gpu &gpu_;
    NotifyConfig cfg_;
    svc::NotifySettings set_;
    NotifyImages images_;
    kit::Ui measure_;
    std::function<void(const NotifyAction &)> handler_;
    std::vector<std::unique_ptr<Card>> cards_;
    std::vector<std::pair<NoteCard, std::pair<int, bool>>> waiting_;
    ms_handle tick_ = 0;
    double px_ = -1e4, py_ = -1e4;
    uint32_t material_ = MS_MATERIAL_NONE;
public:
    void setGlass(uint32_t m) { material_ = m; }
};

class NotifyCenter {
public:
    NotifyCenter(const Host &host, Gpu &gpu);
    ~NotifyCenter();
    void setHandler(std::function<void(const NotifyAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    void open(const hero::Launch &l, bool byKey = false);
    void close();
    void toggle(const hero::Launch &l, bool byKey = false) { open_ ? close() : open(l, byKey); }
    size_t count() const { return cards_.size(); }
    // The list changed (or the theme): what it shows, newest first.
    void setCards(std::vector<NoteCard> cards);
    void update(const NotifyConfig &cfg);
    ms_rect box() const;
    void setGlass(uint32_t material);

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods = 0);
    // The keyboard in it (base/popout_keys.hpp).
    PopoutKeys &keys() { return keys_; }
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    void destroyNode();
    bool contains(double x, double y) const;
    void damage();
    bool onEvent(const kit::Event &e);
    void reveal(const kit::AccessNode &n);
    std::optional<std::string> way(const kit::AccessNode &n, uint32_t sym) const;
    size_t cardOf(const std::string &id) const;  // the card a control's on; cards_.size(): none
    void emit(const NotifyAction &a) { if (handler_) handler_(a); }

    const Host &host_;
    Gpu &gpu_;
    NotifyConfig cfg_;
    hero::Sheet heroSheet_;
    kit::Ui ui_;
    PopoutKeys keys_;
    NotifyImages images_;
    std::function<void(const NotifyAction &)> handler_;
    std::vector<NoteCard> cards_;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    bool open_ = false, closing_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0, w_ = 420, h_ = 560, scroll_ = 0, content_ = 0;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ui
