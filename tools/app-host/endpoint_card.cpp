#include "endpoint_card.hpp"

#include "util/i18n.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"

#include "include/core/SkCanvas.h"

#include <linux/input-event-codes.h>
#include <time.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace swapp {

namespace plugins = stillwater::plugins;
namespace kit = stillwater::ui::kit;

namespace {
constexpr float kW = 460, kH = 340, kPad = 24, kFooterH = 68, kRow = 56, kListH = 2.5f * kRow + 8;

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

WindowSpec spec(const std::string &appName, bool list) {
    WindowSpec s;
    s.appId = "myshell-dialog:stillwater-endpoint";  // a dialog: it floats (the core's rule)
    s.title = "A server for " + appName;
    s.width = int(kW), s.height = int(kH + (list ? kListH + 10 : 0)), s.minWidth = 380, s.minHeight = s.height - 20;
    return s;
}
}  // namespace

void HostWindow::motion(double x, double y) {
    ui_.pointerMove(float(x), float(y));
    if (ui_.takeDirty()) dirty_ = true;
    d_.cursor(ui_.under(kit::kClick).empty() ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
}

void HostWindow::leave() {
    ui_.pointerLeave();
    pressed_ = false;
    dirty_ = true;
}

void HostWindow::press(uint32_t b, bool down) {
    dirty_ = true;
    if (down) {
        pressed_ = true;
        ui_.press(b);
        return;
    }
    if (!pressed_) return;
    pressed_ = false;
    act(ui_.release(b));  // may finish (and destroy this)
}

EndpointCard::EndpointCard(Display &d, const stillwater::ui::Theme &theme, const std::string &appName, const plugins::EndpointDecl &e,
                           const std::string &current, std::unique_ptr<stillwater::net::Search> search)
    : HostWindow(d, theme, spec(appName, search != nullptr)), appName_(appName), e_(e), search_(std::move(search)) {
    if (!current.empty()) field_.set(current, monoMs()), field_.all = true;
}

void EndpointCard::submit() {
    std::string at;
    if (plugins::parseAddress(field_.text, e_.port, at, error_)) finish(at);
    else dirty_ = true;
}

void EndpointCard::readable() {
    search_->read(found_);
    dirty_ = true;
}

namespace {
std::string addressOf(const stillwater::net::Found &f) { return f.host + ":" + std::to_string(f.port); }
}  // namespace

float EndpointCard::listMax() const { return std::max(0.f, kRow * float(found_.size()) + 8 - kListH); }

void EndpointCard::scroll(double dy) {
    scroll_ = std::clamp(scroll_ + float(dy), 0.f, listMax());
    dirty_ = true;
}

// Into the field, where it is seen before Connect.
void EndpointCard::pick(size_t i) {
    field_.set(addressOf(found_[i]), monoMs());
    error_.clear();
    scroll_ = std::clamp(scroll_, std::max(0.f, kRow * float(i + 1) + 8 - kListH), kRow * float(i));
    dirty_ = true;
}

void EndpointCard::act(const kit::Event &e) {
    if (e.kind != kit::Event::Click) return;
    std::string row;
    if (e.under("ep/found/", &row)) {
        for (size_t i = 0; i < found_.size(); ++i)
            if (row == addressOf(found_[i])) return pick(i);
        return;
    }
    if (e.is("ep/ok")) submit();
    else if (e.is("ep/cancel")) finish("");
}

void EndpointCard::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    constexpr uint32_t kCtrl = 2, kNotText = 2 | 4 | 8;  // MS_MOD_*
    if (sym == XKB_KEY_Escape) return finish("");
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) return submit();
    if ((sym == XKB_KEY_Down || sym == XKB_KEY_Up) && !found_.empty()) {
        size_t at = 0;
        while (at < found_.size() && addressOf(found_[at]) != field_.text) ++at;
        const bool none = at == found_.size();
        return pick(sym == XKB_KEY_Down ? (none ? 0 : std::min(at + 1, found_.size() - 1)) : (none ? found_.size() - 1 : at - (at > 0)));
    }
    dirty_ = true;
    const bool typed = !utf8.empty() && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f && !(mods & kNotText);
    std::string text = typed ? utf8 : std::string();
    if ((mods & kCtrl) && (sym == XKB_KEY_v || sym == XKB_KEY_V) && paste)
        for (char c : paste())
            if ((unsigned char)c > 0x20 && text.size() < 300) text += c;
    error_.clear();
    if (!text.empty()) field_.insert(text, monoMs());
    else if (!typed) field_.key(sym, mods, monoMs());
}

void EndpointCard::replaceText(const std::string &text) {
    field_.set(text, monoMs());
    error_.clear();
    dirty_ = true;
}

void EndpointCard::paint() {
    using stillwater::i18n::tr;
    const auto with = [](std::string t, const char *name, const std::string &v) {
        if (const size_t at = t.find(name); at != std::string::npos) t.replace(at, std::char_traits<char>::length(name), v);
        return t;
    };
    dirty_ = false;
    SkCanvas *c = wl_->record();
    const float W = float(wl_->width), H = float(wl_->height), tw = W - 2 * kPad;
    ui_.begin(c, d_.gpu(), theme_, monoMs(), 12, W, H);
    const kit::Palette &P = ui_.pal();
    kit::fill(ui_, {0, 0, W, H}, 0, P.windowBody);

    kit::label(ui_, e_.title, {kPad, 18, tw, 30}, kit::type::titleLarge, P.colorOnSurface);
    float y = 54;
    const auto para = [&](const std::string &s, kit::Font f, stillwater::ui::Rgba col, int n) {
        y = kit::lines(ui_, kit::wrap(ui_, s, f, tw, n), kPad, y + f.size, f.size * 1.4f, f, col) + 6;
    };
    para(with(tr("endpoint.what", "{app} connects to the address you give here, and to no other in its place."), "{app}", appName_), kit::type::bodyMedium,
         P.colorOnSurface, 2);
    y += 6;
    if (search_) {
        kit::label(ui_, tr("endpoint.found", "On your network"), {kPad, y, tw, 24}, kit::type::labelLarge, P.primary);
        y += 28;
        const kit::Box box{kPad, y, tw, kListH};
        kit::fill(ui_, box, kit::radiusMd, P.surfaceContainer);
        if (found_.empty()) {
            const bool looking = search_->fd() >= 0;
            std::string say = !search_->error().empty() ? with(tr("endpoint.noFind", "Can't look: {why}."), "{why}", search_->error())
                              : looking ? tr("endpoint.looking", "Looking for servers that announce themselves…")
                                        : tr("endpoint.none", "None announced itself. Many don't: type its address below.");
            kit::lines(ui_, kit::wrap(ui_, say, kit::type::bodyMedium, tw - 32, 3), kPad + 16, y + 32, 20, kit::type::bodyMedium, P.colorOnSurfaceVariant);
        } else {
            scroll_ = std::clamp(scroll_, 0.f, listMax());
            const kit::Ui::Scope inside(ui_, box);
            for (size_t i = 0; i < found_.size(); ++i) {
                const auto &f = found_[i];
                const float ry = y + 4 + kRow * float(i) - scroll_;
                if (ry > y + kListH || ry + kRow < y) continue;
                const std::string at = addressOf(f);
                kit::listRow(ui_, "ep/found/" + at, {kPad + 4, ry, tw - 8, kRow},
                             {.icon = "dns", .text = f.name, .supportingText = at + (f.host == f.address ? "" : " · " + f.address), .selected = field_.text == at, .zoomHover = false});
            }
        }
        y += kListH + 12;
    }
    kit::TextFieldSpec fs;
    fs.placeholder = "192.168.1.10" + (e_.port ? std::string() : ":1234");
    fs.icon = "lan";
    fs.error = !error_.empty();
    kit::textField(ui_, "ep/field", {kPad, y, tw, 48}, field_, fs);
    y += 56;

    // What is known of it so far.
    std::string at, why;
    const bool good = plugins::parseAddress(field_.text, e_.port, at, why);
    if (!error_.empty()) para(error_, kit::type::bodySmall, P.errorColor, 2);
    else if (e_.port) para(with(tr("endpoint.port", "Port {port} unless you add another, as in name:1234."), "{port}", std::to_string(e_.port)), kit::type::bodySmall, P.colorOnSurfaceVariant, 2);
    else para(tr("endpoint.needPort", "A name or address with its port, as in name:1234."), kit::type::bodySmall, P.colorOnSurfaceVariant, 2);
    if (e_.tls) {
        para(tr("endpoint.tls", "Encrypted, and the server has to prove who it is."), kit::type::bodySmall, P.colorOnSurfaceVariant, 2);
    } else if (good && !plugins::hostIsLocal(at[0] == '[' ? at.substr(1, at.find(']') - 1) : at.substr(0, at.rfind(':')))) {
        para(with(tr("endpoint.clear", "The system doesn't encrypt this. If the server is on the internet, others on the way can read it unless {app} encrypts it itself."),
                  "{app}", appName_),
             kit::type::bodySmall, P.warningOrange, 3);
    }

    const kit::PillSpec ok{.text = tr("common.connect", "Connect"), .variant = kit::PillVariant::Filled, .compact = false, .enabled = !field_.text.empty()};
    const kit::PillSpec cancel{.text = tr("common.cancel", "Cancel"), .variant = kit::PillVariant::Text, .compact = false};
    const float ow = kit::pillWidth(ui_, ok), cw = kit::pillWidth(ui_, cancel), by = H - kFooterH + (kFooterH - 40) / 2;
    kit::pillButton(ui_, "ep/ok", W - kPad - ow, by, ok);
    kit::pillButton(ui_, "ep/cancel", W - kPad - ow - 8 - cw, by, cancel);
    ui_.end();
    wl_->touch(ui_.touchAreas());
    wl_->present();
    if (ui_.moving()) dirty_ = true;
}

}  // namespace swapp
