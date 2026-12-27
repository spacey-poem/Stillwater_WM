#include "shell_ui/base/dnd.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace stillwater::ui {

Dnd::~Dnd() { dropIcon(); }

void Dnd::target(ms_handle node, DropTarget *t) {
    if (!node) return;
    if (t) {
        targets_[node] = t;
        host_.nodeDrop(node, true);
    } else if (targets_.erase(node)) {
        host_.nodeDrop(node, false);
    }
}

const std::vector<std::string> &Dnd::textTypes() {
    static const std::vector<std::string> t = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", "text/uri-list"};
    return t;
}

int Dnd::pickText(const std::vector<std::string_view> &mimes) {
    for (const std::string &want : textTypes())
        for (size_t i = 0; i < mimes.size(); ++i)
            if (mimes[i] == want) return int(i);
    return -1;
}

std::string Dnd::textOf(std::string_view mime, std::string_view data) {
    if (mime != "text/uri-list") return std::string(data);
    // Files dropped as text: their paths (percent-decoded), one a line; comments skipped.
    std::string out;
    size_t at = 0;
    while (at < data.size()) {
        size_t nl = data.find('\n', at);
        if (nl == std::string_view::npos) nl = data.size();
        std::string_view line = data.substr(at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file://", 0) == 0) {
            line.remove_prefix(7);
            if (const size_t slash = line.find('/'); slash != std::string_view::npos) line.remove_prefix(slash);
        }
        std::string dec;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '%' && i + 2 < line.size() + 0 && std::isxdigit(static_cast<unsigned char>(line[i + 1])) && std::isxdigit(static_cast<unsigned char>(line[i + 2]))) {
                dec += char(std::strtol(std::string(line.substr(i + 1, 2)).c_str(), nullptr, 16));
                i += 2;
            } else {
                dec += line[i];
            }
        }
        if (!out.empty()) out += '\n';
        out += dec;
    }
    return out;
}

bool Dnd::startText(DragSource *src, const std::string &text, uint32_t actions, const Icon &icon, double px, double py) {
    std::vector<Host::DndItem> items;
    for (const std::string &m : textTypes())
        if (m != "text/uri-list") items.push_back({m, text});
    return start(src, items, actions, icon, px, py);
}

bool Dnd::start(DragSource *src, const std::vector<Host::DndItem> &items, uint32_t actions, const Icon &icon, double px, double py) {
    if (!host_.canDnd() || items.empty() || host_.sessionLocked()) return false;
    host_.dndStart(items, actions);  // refused (the button is up already): onDndEnd() comes
    source_ = src;
    iconSpec_ = icon;
    dropIcon();
    if (icon.canvas && host_.canView() && icon.w > 0 && icon.h > 0) {
        icon_ = host_.nodeCreate(MS_NODE_VIEW);
        if (icon_) {
            host_.nodeView(icon_, icon.canvas, icon.crop);
            host_.nodeSet(icon_, Node().screen().rect(int32_t(std::lround(px - icon.hotX)), int32_t(std::lround(py - icon.hotY)), int32_t(std::ceil(icon.w)),
                                                       int32_t(std::ceil(icon.h)))
                                     .radius(icon.radius)
                                     .z(50.f)
                                     .opacity(0.85f)
                                     .catchPointer(false)
                                     .instant());
        }
    }
    return true;
}

void Dnd::forget(DragSource *src) {
    if (source_ == src) source_ = nullptr;
}

void Dnd::pointer(double x, double y) {
    if (!icon_) return;
    host_.nodeSet(icon_, Node().rect(int32_t(std::lround(x - iconSpec_.hotX)), int32_t(std::lround(y - iconSpec_.hotY)), int32_t(std::ceil(iconSpec_.w)),
                                     int32_t(std::ceil(iconSpec_.h)))
                             .instant());
}

uint32_t Dnd::over(ms_handle node, double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) {
    auto it = targets_.find(node);
    return it == targets_.end() ? 0 : it->second->dndOver(x, y, mimes, actions, own, mime);
}

void Dnd::leave(ms_handle node) {
    if (auto it = targets_.find(node); it != targets_.end()) it->second->dndLeave();
}

void Dnd::drop(ms_handle node, double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) {
    if (auto it = targets_.find(node); it != targets_.end()) it->second->dndDrop(x, y, mime, data, action, own);
}

void Dnd::end(bool dropped, uint32_t action) {
    dropIcon();
    DragSource *src = source_;
    source_ = nullptr;
    if (src) src->dndEnd(dropped, action);
}

void Dnd::dropIcon() {
    if (icon_) host_.nodeDestroy(icon_);
    icon_ = 0;
}

}  // namespace stillwater::ui
