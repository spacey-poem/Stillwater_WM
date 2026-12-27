// Files on the accessibility bus (AT-SPI): libs/ui/ui/a11y does it, this is what only the app knows.
#include "app.hpp"

#include <algorithm>

namespace files {
using stillwater::ui::AccessServer;

void App::accessStart() {
    access_ = std::make_unique<stillwater::ui::AccessWindow>(
        ui_, stillwater::ui::AccessHooks{
                 .button =
                     [this](SkPoint at, bool down) {
                         // The views ask where the pointer is, not only what was hit
                         const double x = px_, y = py_;
                         px_ = at.x(), py_ = at.y();
                         // Two presses by a reader are two presses, never a double click
                         lastItemClick_ = lastAddrClick_ = 0;
                         onButton(kit::Ui::kLeftButton, down, 0);
                         px_ = x, py_ = y;
                         lastItemClick_ = lastAddrClick_ = 0;
                     },
                 .replaceText = [this](const std::string &text) { accessReplaceText(text); },
                 .own = [this](const AccessServer::Request &r, const kit::AccessNode &n) { return accessOwn(r, n); },
             });
    ui_.setFocusable(true);
    access_->start("Files");
}

void App::accessReplaceText(const std::string &text) {
    if (!focus_) return;
    if (focus_ == 3 || focus_ == 10) {
        kit::TextArea &area = focus_ == 3 ? commentEdit_ : page_.docUi.note;
        area.assign(text, text.size(), text.size(), monoMs());  // one undo step
        dirty_ = true;
        return;
    }
    auto &e = editFor(focus_);
    e.all = false;
    e.cursor = e.text.size();
    input_.edit(text, "", uint32_t(e.text.size()), 0);
}

bool App::accessOwn(const AccessServer::Request &r, const kit::AccessNode &n) {
    using Request = AccessServer::Request;
    const bool file = n.id.rfind("file/", 0) == 0 || n.id.rfind("dlcard/", 0) == 0;
    if (file && (r.kind == Request::Open || r.kind == Request::Menu)) {
        // By the path: the folder may have been read again since
        const std::string path = n.is.key.substr(n.is.key.find(':') + 1);
        const auto &items = fsModel_.items();
        const auto it = std::find_if(items.begin(), items.end(), [&](const FileItem &f) { return f.path == path; });
        if (it == items.end()) return true;
        const int at = int(it - items.begin());
        if (r.kind == Request::Open) {
            openItem(at);
        } else if (!pick_) {
            openPage(at, false);
        } else {
            menuTargetItem_ = at;
            menuX_ = n.x + n.w / 2, menuY_ = n.y + n.h / 2;
            menuScroll_ = 0.f;
            contextMenuOpen_ = true;
        }
        dirty_ = true;
        return true;
    }
    if (r.kind == Request::Focus && !kit::FocusMap::isField(n.is.role)) return kbGrab(n);
    if (r.kind == Request::SetValue && n.id == "folder/scrollbar") {
        setFolderScrollImmediate(r.value);
        dirty_ = true;
        return true;
    }
    if (r.kind == Request::Reveal) {
        const float top = 96.f, bottom = float(wl_.height) - 48.f;
        const float by = n.y < top ? n.y - top : n.y + n.h > bottom ? n.y + n.h - bottom : 0.f;
        if (file) setFolderScrollImmediate(folderScroll_ + by);
        else if (page_.open && n.id.rfind("page/", 0) == 0) page_.scroll = std::clamp(page_.scroll + by, 0.f, page_.maxScroll);
        dirty_ = true;
        return true;
    }
    return false;
}

}  // namespace files
