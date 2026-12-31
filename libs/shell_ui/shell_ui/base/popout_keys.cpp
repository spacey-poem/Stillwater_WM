#include "shell_ui/base/popout_keys.hpp"

#include <utility>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr uint32_t kTab = 0xff09, kIsoLeftTab = 0xfe20, kMenu = 0xff67, kF10 = 0xffc7, kF6 = 0xffc3;

bool modifier(uint32_t s) { return (s >= 0xffe1 && s <= 0xffee) || s == 0xfe03 || s == 0xfe11 || s == 0xff7e || s == 0xff7f; }
bool functionKey(uint32_t s) { return s >= 0xffbe && s <= 0xffe0; }
// What a keyboard types or edits with, not a volume key.
bool typed(uint32_t s) { return (s >= 0x20 && s < 0xfd00) || (s >= 0xff00 && s <= 0xffff && !functionKey(s)) || (s >= 0x1000000 && s < 0x1008ff00); }
}  // namespace

PopoutKeys::PopoutKeys(const Host &host, Ui &ui, std::vector<std::string> order, std::string home, Hooks hooks)
    : host_(host), ui_(ui), home_(std::move(home)), hooks_(std::move(hooks)) {
    rules_.order = std::move(order);
    rules_.itemsAsDrawn = {"list"};
}

PopoutKeys::~PopoutKeys() {
    if (timer_) host_.timerCancel(timer_);
}

void PopoutKeys::opened(bool byKey) {
    closed();
    dirty_ = on_ = true;
    was_ = std::move(nav_);
    nav_ = std::make_unique<KeyNav>(ui_, dirty_,
                                    KeyNav::Hooks{
                                        .rules = [this] { return rules_; },
                                        .home = home_,
                                        .button = [this](SkPoint, uint32_t b, bool down) { hooks_.button(b, down); },
                                        .key = [this](uint32_t sym, uint32_t mods, const std::string &) { replay_ = true, key(sym, mods), replay_ = false; },
                                        .typing = [] { return false; },
                                        .stopTyping = [] {},
                                        .selectAll = [] {},
                                        .inTerminal = [] { return false; },
                                        .terminal = [](bool) {},
                                        .reveal = [this](const FocusMap &m, int i) { if (hooks_.reveal && m.regionOf(i) == home_) hooks_.reveal(m[i]); },
                                    });
    if (byKey) nav_->key(kTab, 0, {}), go();
}

void PopoutKeys::closed() {
    if (timer_) host_.timerCancel(std::exchange(timer_, 0));
    if (!std::exchange(on_, false)) return;
    ui_.setAccess(false, Ui::kForKeyboard);
    ui_.setFocus({});
}

void PopoutKeys::go() {
    if (dirty_) hooks_.damage();
}

bool PopoutKeys::key(uint32_t sym, uint32_t mods) {
    if (!on_ || modifier(sym) || (mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO))) return false;
    const bool tab = sym == kTab || sym == kIsoLeftTab;
    if (!active() && !tab) return false;
    if (!typed(sym) && !tab && sym != kF6 && sym != kF10) return false;
    if (hooks_.way && (replay_ || (!dirty_ && !nav_->waiting())))
        if (const auto n = held())
            if (const auto id = hooks_.way(*n, sym)) {
                for (const AccessNode &to : ui_.accessNodes())
                    if (!id->empty() && to.id == *id) {
                        nav_->grab(to);
                        break;
                    }
                go();
                return true;
            }
    if (sym == kMenu || (sym == kF10 && (mods & MS_MOD_SHIFT))) nav_->second();
    else nav_->key(sym, mods, {});
    go();
    return true;
}

void PopoutKeys::pointer() {
    if (on_) nav_->pointer(), go();
}

void PopoutKeys::turned() {
    if (on_) nav_->restart(home_), go();
}

void PopoutKeys::before() {
    if (!on_) return;
    nav_->sync();
    dirty_ = false;
}

// What waited for the frame may close the popout or change what it shows: outside the paint.
void PopoutKeys::after() {
    if (!on_ || timer_ || !(nav_->waiting() || (!nav_->holds().empty() && ui_.focusLost()))) return;
    timer_ = host_.timerStart(1, false);
}

bool PopoutKeys::timer(ms_handle t) {
    if (!t || t != timer_) return false;
    timer_ = 0;
    if (on_) nav_->painted(), go();
    return true;
}

std::optional<AccessNode> PopoutKeys::held() const {
    if (!on_ || nav_->holds().empty()) return {};
    for (AccessNode &n : ui_.accessNodes())
        if (n.key == nav_->holds()) return std::move(n);
    return {};
}

std::string PopoutKeys::intro() const {
    std::string out;
    const std::vector<AccessNode> nodes = ui_.accessNodes();
    for (const AccessNode &n : nodes) {
        if (n.parent < 0 || nodes[size_t(n.parent)].key != "g:" + home_) continue;
        if (n.is.role != Role::Label && n.is.role != Role::Heading) break;
        out += (out.empty() ? "" : ", ") + n.is.name;
    }
    return out;
}

}  // namespace stillwater::ui
