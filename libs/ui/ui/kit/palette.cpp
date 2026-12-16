#include "ui/kit/palette.hpp"

namespace stillwater::ui::kit {

namespace {
Rgba hex(uint32_t v) { return {float((v >> 16) & 0xff) / 255.f, float((v >> 8) & 0xff) / 255.f, float(v & 0xff) / 255.f, 1}; }
}  // namespace

Palette Palette::from(const Theme &t) {
    Palette p;
    p.dark = t.dark;
#define X(name, d, l) p.name = t.role(#name, hex(t.dark ? d : l));
    MYSHELL_KIT_ROLES(X)
#undef X
    p.chargingColor = hex(t.dark ? 0x81C995 : 0x1E8E3E);
    p.mutedColor = hex(t.dark ? 0x8AB4F8 : 0x1A73E8);
    p.privacyAccent = hex(t.dark ? 0xB34700 : 0xFFB560);
    p.colorOnPrivacyAccent = hex(t.dark ? 0xFFFFFF : 0x2E1500);
    p.warningOrange = hex(t.dark ? 0xFF9450 : 0xC24E00);
    p.colorOnWarningOrange = hex(t.dark ? 0x2E1500 : 0xFFFFFF);
    p.linkColor = hex(t.dark ? 0x8AB4F8 : 0x1A5FCC);
    {
        static constexpr uint32_t dark[4] = {0x3987e5, 0xd95926, 0x199e70, 0xc98500};
        static constexpr uint32_t light[4] = {0x2a78d6, 0xeb6834, 0x1baf7a, 0xeda100};
        for (int i = 0; i < 4; ++i) p.chartSeries[i] = hex(t.dark ? dark[i] : light[i]);
    }
    p.windowBar = t.dark ? p.surfaceContainerHigh : p.surfaceContainer;
    p.windowBody = t.dark ? p.surfaceContainer : tint(p.surfaceContainerLow, Rgba{1, 1, 1, 0.5f});
    p.windowCard = t.dark ? p.surfaceContainerHighest : p.surfaceContainerLowest;
    return p;
}

}  // namespace stillwater::ui::kit
