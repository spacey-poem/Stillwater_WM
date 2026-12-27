// What counts as a control, which action presses it and how its keys read (services/atspi_rules.hpp).
// The samples are what Chrome, Nautilus and GNOME Calculator gave.

#include "services/atspi_rules.hpp"

#include <cstdio>

using namespace stillwater::svc::atspi;

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) std::printf("FAIL %s\n", what), ++failures;
}
#define CHECK(c) check((c), #c)
}  // namespace

int main() {
    CHECK(isPressable("button"));
    CHECK(isPressable("page tab"));
    CHECK(isPressable("slider"));
    CHECK(isValueRole("slider"));
    CHECK(isValueRole("spin button"));
    CHECK(!isValueRole("button"));
    CHECK(isPasswordRole("password text"));
    CHECK(!isPasswordRole("entry"));
    CHECK(!isPressable("label"));
    CHECK(!isPressable("frame"));
    CHECK(!isPressable("entry"));
    CHECK(!isPressable("password text"));
    CHECK(isDocument("document web"));
    CHECK(!isDocument("panel"));

    CHECK(pressIndex({{"Click", ";;"}}) == 0);
    CHECK(pressIndex({{"", ""}, {"", ""}}) == 0);                               // Chromium
    CHECK(pressIndex({{"clipboard.copy", ""}, {"menu.popup", ""}}) == -1);       // a GTK4 label's own
    CHECK(pressIndex({{"row.properties", ""}, {"Click", ""}}) == 1);
    CHECK(pressIndex({{"row.properties", ""}, {"Klicken", ""}}) == 1);           // translated
    CHECK(pressIndex({}) == -1);
    {
        std::string k;
        CHECK(splitName("Open Folder... Ctrl+K Ctrl+O", k) == "Open Folder..." && k == "Ctrl+K Ctrl+O");  // VS Code
        CHECK(splitName("Go Back (Ctrl+Alt+-)", k) == "Go Back" && k == "Ctrl+Alt+-");
        CHECK(splitName("New tab (Ctrl+T)", k) == "New tab" && k == "Ctrl+T");
    }

    CHECK(keysText("").empty());
    CHECK(keysText(";;").empty());
    CHECK(keysText("s").empty());  // an access key: with what isn't said
    CHECK(keysText("n;<Alt>f:n;<Control>n") == "Ctrl+N");
    CHECK(keysText("<Primary><Shift>s") == "Ctrl+Shift+S");
    CHECK(keysText("p;<Alt>fp;<Control>p") == "Ctrl+P");          // LibreOffice: a real one
    CHECK(keysText("t;<Alt>tt;<Control>T").empty());              // and Ctrl+F7, given as the mnemonic
    CHECK(keysText("c;<Alt>hc;<Shift>C").empty() && keysText("y;<Alt>oxy;<Shift>y").empty());
    CHECK(keysText("s;<Alt>d").empty());                          // no accelerator at all
    CHECK(keysText("l;<Alt>eel;<Shift><Control> ") == "Shift+Ctrl+Space");
    CHECK(keysText("Ctrl+Shift+T") == "Ctrl+Shift+T");
    CHECK(keysText("Alt+Left") == "Alt+Left");
    CHECK(keysText("Ctrl++") == "Ctrl++");
    CHECK(keysText(";;F5") == "F5");
    CHECK(keysText("<Control").empty());
    CHECK(keysText("H;;F1") == "F1");
    CHECK(keysText("K;;Control+?") == "Ctrl+?");
    CHECK(isPressable("menu item radio"));
    CHECK(!isPressable("menu"));
    CHECK(isDialog("alert"));

    const auto split = [](const char *name) {
        std::string keys;
        const std::string n = splitName(name, keys);
        return n + "|" + keys;
    };
    CHECK(split("Print… Ctrl+P") == "Print…|Ctrl+P");
    CHECK(split("Full screen F11") == "Full screen|F11");
    CHECK(split("Delete browsing data… Ctrl+Shift+Del") == "Delete browsing data…|Ctrl+Shift+Del");
    CHECK(split("New tab (Ctrl+T)") == "New tab|Ctrl+T");
    CHECK(split("Tabs (3)") == "Tabs (3)|");
    CHECK(split("Find and edit") == "Find and edit|");
    CHECK(split("See terms+conditions") == "See terms+conditions|");
    CHECK(split("F5") == "F5|");
    CHECK(split("") == "|");
    if (!failures) std::printf("ok\n");
    return failures != 0;
}
