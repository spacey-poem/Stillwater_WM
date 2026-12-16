#include "stillwater/bar_widget.hpp"
#include "services/scratch_store.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/text_area.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace stillwater::sdk {

namespace bar = stillwater::bar;
namespace kit = stillwater::ui::kit;
namespace svc = stillwater::svc;

class ScratchpadBarWidget final : public bar::BarWidgetPlugin {
public:
    std::string id() const override { return "scratchpad"; }
    std::string version() const override { return "1.0.0"; }

    bar::BarWidgetSpec spec() const override {
        return {
            .id = "scratchpad",
            .title = "Scratchpad",
            .tooltip = "Quick multi-page notes",
            .iconName = "edit_note",
            .width = 360.f,
            .height = 440.f,
            .position = 10,
            .autoClose = false,
            .draggable = true,
            .wantsKeyboard = true,
        };
    }

    void init(bar::BarWidgetHost &host) override {
        BarWidgetPlugin::init(host);
        const std::string dir = host.storageDir();
        const std::string storePath = dir.empty() ? std::string{} : (dir + "/scratchpad.json");
        store_ = std::make_unique<svc::ScratchStore>(storePath);
        store_->load();
        loadCurrentPage();
    }

    void onOpen() override {
        if (store_) {
            store_->load();
            loadCurrentPage();
        }
    }

    void onClose() override {
        flushEdits();
    }

    void render(kit::Ui &ui, kit::Box bounds) override {
        lastUi_ = &ui;
        const auto &P = ui.pal();
        constexpr float kPad = 12.f;
        constexpr float kHeaderH = 44.f;

        kit::rect(ui, bounds, 18.f, P.surfaceContainer, 1.f, kit::fade(P.outlineVariant, 0.45f));

        // ── Header ──
        const float hx = bounds.x + kPad;
        const float hy = bounds.y + 6.f;
        kit::label(ui, "Scratchpad", {hx, hy, 120.f, 32.f}, kit::type::titleMedium, P.colorOnSurface);

        const auto pages = store_ ? store_->pages() : std::vector<const svc::ScratchStore::Note *>{};
        const int total = int(pages.size());
        const int idx = currentIndex(pages);

        float rx = bounds.right() - kPad - 32.f;
        kit::iconButton(ui, "scratch/close", rx, hy, {.icon = "close", .size = 32.f, .iconSize = 18.f});
        rx -= 34.f;
        kit::iconButton(ui, "scratch/delete", rx, hy, {
            .icon = "delete", .size = 32.f, .iconSize = 18.f, .enabled = total > 1, .tip = "Delete page"
        });
        rx -= 34.f;
        kit::iconButton(ui, "scratch/add", rx, hy, {.icon = "add", .size = 32.f, .iconSize = 18.f, .tip = "New page"});
        rx -= 34.f;
        kit::iconButton(ui, "scratch/next", rx, hy, {
            .icon = "chevron_right", .size = 32.f, .iconSize = 18.f, .enabled = idx + 1 < total
        });
        rx -= 44.f;
        kit::label(ui, std::to_string(idx + 1) + " / " + std::to_string(std::max(1, total)),
                   {rx, hy, 44.f, 32.f}, kit::type::labelMedium, P.colorOnSurfaceVariant, kit::Align::Center);
        rx -= 34.f;
        kit::iconButton(ui, "scratch/prev", rx, hy, {
            .icon = "chevron_left", .size = 32.f, .iconSize = 18.f, .enabled = idx > 0
        });

        kit::fill(ui, {bounds.x + kPad, bounds.y + kHeaderH, bounds.w - 2 * kPad, 1.f}, 0,
                  kit::fade(P.outlineVariant, 0.35f));

        // ── Editor Area ──
        textBox_ = {bounds.x + kPad, bounds.y + kHeaderH + 8.f, bounds.w - 2 * kPad,
                    std::max(40.f, bounds.h - kHeaderH - kPad - 8.f)};
        area_.draw(ui, textBox_, {
            .font = kit::type::bodyMedium.px(13),
            .placeholder = "Write a note…",
            .focused = true,
        });
    }

    bool handleEvent(const kit::Event &e) override {
        if (!store_) return false;
        if (e.is("scratch/close")) {
            flushEdits();
            if (host_) host_->close();
            return true;
        }
        if (e.is("scratch/add")) {
            flushEdits();
            if (store_->add()) loadCurrentPage();
            if (host_) host_->wake();
            return true;
        }
        if (e.is("scratch/delete")) {
            if (store_->remove(store_->currentId())) loadCurrentPage();
            if (host_) host_->wake();
            return true;
        }
        const auto pages = store_->pages();
        const int idx = currentIndex(pages);
        if (e.is("scratch/prev") && idx > 0) {
            flushEdits();
            if (store_->current(pages[size_t(idx - 1)]->id)) loadCurrentPage();
            if (host_) host_->wake();
            return true;
        }
        if (e.is("scratch/next") && idx + 1 < int(pages.size())) {
            flushEdits();
            if (store_->current(pages[size_t(idx + 1)]->id)) loadCurrentPage();
            if (host_) host_->wake();
            return true;
        }
        if (e.is("scratch/editor")) {
            if (e.kind == kit::Event::Press) {
                // Focus / caret placement handled by TextArea on next draw or pointer
                if (host_) host_->wake();
                return true;
            }
        }
        return false;
    }

    bool key(uint32_t sym, uint32_t mods) override {
        constexpr uint32_t kCtrl = 4;
        if ((mods & kCtrl) && (sym == XKB_KEY_c || sym == XKB_KEY_C) && area_.hasSelection()) {
            if (host_) host_->copyText(area_.selected());
            return true;
        }
        if ((mods & kCtrl) && (sym == XKB_KEY_x || sym == XKB_KEY_X) && area_.hasSelection()) {
            if (host_) host_->copyText(area_.selected());
            area_.insert("", nowMs_);
            dirtyText_ = true;
            if (host_) host_->wake();
            return true;
        }
        if ((mods & kCtrl) && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
            if (host_) host_->requestPaste();
            return true;
        }
        if (!lastUi_) return false;
        const auto r = area_.key(*lastUi_, sym, mods, nowMs_);
        if (r == kit::TextArea::Key::Edited) {
            dirtyText_ = true;
            lastEditMs_ = nowMs_;
        }
        if (r != kit::TextArea::Key::No) {
            if (host_) host_->wake();
            return true;
        }
        return false;
    }

    bool textInput(const std::string &utf8) override {
        if (utf8.empty()) return false;
        area_.insert(utf8, nowMs_);
        dirtyText_ = true;
        lastEditMs_ = nowMs_;
        if (host_) host_->wake();
        return true;
    }

    void onPaste(const std::string &text) override {
        if (text.empty()) return;
        area_.insert(text, nowMs_);
        dirtyText_ = true;
        flushEdits();
        if (host_) host_->wake();
    }

    void tick(uint64_t nowMs) override {
        nowMs_ = nowMs;
        if (dirtyText_ && nowMs >= lastEditMs_ + 300) {
            flushEdits();
        }
    }

private:
    int currentIndex(const std::vector<const svc::ScratchStore::Note *> &pages) const {
        if (!store_) return 0;
        const std::string &cur = store_->currentId();
        for (size_t i = 0; i < pages.size(); ++i) {
            if (pages[i]->id == cur) return int(i);
        }
        return 0;
    }

    void loadCurrentPage() {
        if (!store_) return;
        for (const auto *n : store_->pages()) {
            if (n->id == store_->currentId()) {
                area_.setText(n->text, n->text.size());
                dirtyText_ = false;
                return;
            }
        }
        area_.setText("", 0);
        dirtyText_ = false;
    }

    void flushEdits() {
        if (!store_ || !dirtyText_) return;
        store_->set(store_->currentId(), area_.text());
        dirtyText_ = false;
    }

    std::unique_ptr<svc::ScratchStore> store_;
    kit::Ui *lastUi_ = nullptr;
    kit::TextArea area_;
    kit::Box textBox_;
    bool dirtyText_ = false;
    uint64_t nowMs_ = 0;
    uint64_t lastEditMs_ = 0;
};

} // namespace stillwater::sdk

STILLWATER_BAR_WIDGET_PLUGIN(stillwater::sdk::ScratchpadBarWidget)
