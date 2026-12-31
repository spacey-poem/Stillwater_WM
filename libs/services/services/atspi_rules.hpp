#pragma once
// What the AT-SPI2 reader (atspi_reader.hpp) makes of an app's controls: which ones a person
// presses, which of a control's actions is the press, how its keys read, and what tells two
// controls of the same name apart. No D-Bus here: tests/atspi_rules_test.cpp.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct sd_bus;

namespace stillwater::svc::atspi {

// The accessibility bus, for a thread of one's own (atspi_reader.cpp); null: there is none.
sd_bus *openBus();

struct Action {
    std::string name, keys;  // as GetActions gives them; the name may be translated
};

// The states read (bits of GetState's first word, verified against Atspi.StateType).
constexpr uint32_t kActive = 1u << 1, kChecked = 1u << 4, kEditable = 1u << 7, kEnabled = 1u << 8,
                   kExpandable = 1u << 9, kExpanded = 1u << 10, kFocused = 1u << 12, kPressed = 1u << 20,
                   kSelected = 1u << 23, kSensitive = 1u << 24, kShowing = 1u << 25, kVisible = 1u << 30;
constexpr uint32_t kHasPopup = 1u << 10;  // of the second word (state 42): a press opens a menu

// A web page or an embedded document: the app's content, not its controls.
bool isDocument(std::string_view role);
// A control one presses (a button, a tab, a menu item, a check box...), not a label or a container.
bool isPressable(std::string_view role);
// A control exposing org.a11y.atspi.Value (slider, spinbox, progress bar, etc.).
bool isValueRole(std::string_view role);
// A password input: its text/value must never be read or exported.
bool isPasswordRole(std::string_view role);
// An item of an open menu.
bool isMenuItem(std::string_view role);
// A window or bubble that wants an answer (or says something): what a press may bring up.
bool isDialog(std::string_view role);
// Chromium's menu items are named with their keys ("Print… Ctrl+P", "New tab (Ctrl+T)"): the name without them, the
// keys into `keys` (untouched if there are none).
std::string splitName(std::string_view name, std::string &keys);
// The index of the action that is the press, or -1. Not always the first: GTK4 lists an app's own
// ("clipboard.copy", "row.properties") under the widget.
int pressIndex(const std::vector<Action> &actions);
// An action's key binding as the menus write it ("Ctrl+Shift+S"), or "". GTK's is
// "mnemonic;sequence;accelerator", with "<Control><Shift>s" for the keys.
std::string keysText(std::string_view binding);

}  // namespace stillwater::svc::atspi
