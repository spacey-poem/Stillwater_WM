// ext::Host without Skia (the kit is what plugins draw with): loads nothing, says why.
#include "ext/ext_host.hpp"

namespace stillwater::ext {

struct Host::Impl {};

Host::Host(Env &) {}
Host::~Host() = default;
bool Host::available() { return false; }
std::string Host::unavailableReason() { return "this interface layer was built without Skia"; }
void Host::start(std::string_view) {}
std::string Host::unload() { return {}; }
bool Host::timer(ms_handle) { return false; }
void Host::poll(bool) {}
void Host::notifySettingChanged(std::string_view, std::string_view) {}
void Host::windowEvent(uint32_t, const Window &) {}
void Host::workspaceEvent(uint32_t) {}
RuleEffect Host::rulesFor(const Window &) const { return {}; }
bool Host::keepsFloating(uint64_t) const { return false; }
void Host::windowGone(uint64_t) {}
std::vector<Command> Host::commands() const { return {}; }
std::string Host::run(const std::string &, const std::vector<std::string> &, std::string *) { return "plugins are off"; }
bool Host::key(uint32_t, uint32_t) { return false; }
std::vector<std::pair<uint32_t, uint32_t>> Host::boundKeys() const { return {}; }
uint32_t Host::keysGen() const { return 0; }
std::vector<desktop::DesktopWidgetPlugin *> Host::desktopWidgets() { return {}; }
std::vector<BarButton> Host::barButtons() const { return {}; }
std::vector<BarButton> Host::shortcuts() const { return {}; }
std::vector<AppInfo> Host::apps() const { return {}; }
std::vector<bar::BarStylePlugin *> Host::barStyles() const { return {}; }
bool Host::ownsBar(const ui::BarView *) { return false; }
std::string Host::barStyleOf(const ui::BarView *) { return {}; }
bool Host::barClick(const std::string &, const ui::hero::Launch &) { return false; }
bool Host::popoutHeld() const { return false; }
bool Host::pour(uint64_t, const PourSource &, bool) { return false; }
uint32_t Host::pourMs(bool) const { return 0; }
bool Host::drawsPopout(const ui::BarView *, const std::string &) const { return false; }
int Host::menuTitles(const ui::BarView *) const { return 0; }
void Host::openPopout(const ui::BarView *, const std::string &, const std::string &, const ui::hero::Launch &, bool, const MenuShape &) {}
void Host::menuShape(const ui::BarView *, const MenuShape &) {}
std::string Host::barPopout() const { return {}; }
void Host::systemChanged(const std::vector<std::string> &) {}
bool Host::popoutOpen() const { return false; }
Host::Typed Host::popoutTyped() const { return {}; }
bool Host::opensPopout(const std::string &) const { return false; }
void Host::dragOpen(const std::string &, const ui::hero::Launch &) {}
ms_rect Host::popoutBox() const { return {}; }
void Host::popoutFrame(const ui::PopoutFrame &) {}
void Host::popoutGlass(uint32_t) {}
bool Host::popoutDressed() const { return false; }
void Host::popoutPointer(double, double) {}
bool Host::popoutButton(uint32_t, bool) { return false; }
bool Host::popoutAxis(double, int32_t, uint32_t) { return false; }
bool Host::popoutKey(uint32_t, uint32_t, uint32_t) { return false; }
bool Host::popoutSettled(ms_handle) { return false; }
bool Host::popoutPaint(ms_handle, const ms_canvas_target &) { return false; }
void Host::closePopout() {}
uint32_t Host::flightMs(const ui::BarView *, bool) const { return 0; }
ms_handle Host::flightOpen(ui::BarView *, const WindowFlight &) { return 0; }
bool Host::flightStep(ui::BarView *, ms_handle, float) { return false; }
void Host::flightAim(ui::BarView *, ms_handle, const ms_rect &, const ms_rect &) {}
void Host::flightClose(ui::BarView *, ms_handle) {}
bool Host::flightPaint(ui::BarView *, ms_handle, const ms_canvas_target &) { return false; }
std::vector<PaletteGroup> Host::paletteGroups(const std::vector<std::string> &, const std::vector<std::string> &) { return {}; }
std::string Host::paletteActivate(const std::string &, const std::string &, const std::string &) { return "plugins are off"; }
std::string Host::startApp(const std::string &, const std::string &, const std::vector<std::string> &) { return "plugins are off"; }
void Host::toggleApp(const std::string &, const std::string &, const ui::hero::Launch &) {}
std::string Host::openerKey(const std::string &, const std::string &) const { return {}; }
bool Host::hasApp(const std::string &, const std::string &) const { return false; }
std::optional<AppPlace> Host::appPlace(const Window &, bool) const { return std::nullopt; }
void Host::rememberPlace(const std::string &, const ms_rect &) {}
std::string Host::msg(std::string_view) { return "plugins are off: " + unavailableReason(); }

}  // namespace stillwater::ext
