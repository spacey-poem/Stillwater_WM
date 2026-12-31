#pragma once

#include <cstddef>

namespace stillwater::ui::kit::lottie {

// Starter Lottie glyphs, taken from the top bar (topbar.cpp). Each is a full
// Skottie JSON document; render with skottie::Animation::Make(json, len) and
// seek() by a 0..1 progress, then render() into a 100x100 box.
struct Glyph {
    const char *name;
    const char *json;
    std::size_t len;
};

extern const char kGearJson[];
extern const std::size_t kGearLen;
extern const char kAppsCloseJson[];
extern const std::size_t kAppsCloseLen;
extern const char kGridListJson[];
extern const std::size_t kGridListLen;
extern const char kVolumeMuteJson[];
extern const std::size_t kVolumeMuteLen;
extern const char kVolumeLevelJson[];
extern const std::size_t kVolumeLevelLen;
extern const char kBrightnessLevelJson[];
extern const std::size_t kBrightnessLevelLen;
extern const char kPlayPauseLoadingJson[];
extern const std::size_t kPlayPauseLoadingLen;

extern const char kDriveActivityJson[];
extern const std::size_t kDriveActivityLen;

extern const char kFolderOpenJson[];
extern const std::size_t kFolderOpenLen;

// The glyphs that show a state (ui/kit/state_glyph.hpp), from the glyph tool: lottie_state_glyphs.cpp.
extern const char kAudioJson[], kBatteryJson[], kNetworkJson[], kNotificationJson[], kClipboardJson[], kDesktopJson[],
    kBluetoothJson[], kDayNightJson[], kLockJson[], kPowerJson[], kSwitchUserJson[], kTileFloatJson[], kPreviousJson[], kNextJson[],
    kSettingsJson[], kMoreJson[], kAppsCloseStateJson[], kAgentJson[];
extern const std::size_t kAudioLen, kBatteryLen, kNetworkLen, kNotificationLen, kClipboardLen, kDesktopLen, kBluetoothLen, kDayNightLen, kLockLen, kPowerLen, kSwitchUserLen, kTileFloatLen, kPreviousLen, kNextLen,
    kSettingsLen, kMoreLen, kAppsCloseStateLen, kAgentLen;

inline const Glyph kGlyphs[] = {
    {"Gear", kGearJson, kGearLen},
    {"AppsClose", kAppsCloseJson, kAppsCloseLen},
    {"GridList", kGridListJson, kGridListLen},
    {"VolumeMute", kVolumeMuteJson, kVolumeMuteLen},
    {"VolumeLevel", kVolumeLevelJson, kVolumeLevelLen},
    {"BrightnessLevel", kBrightnessLevelJson, kBrightnessLevelLen},
    {"PlayPauseLoading", kPlayPauseLoadingJson, kPlayPauseLoadingLen},
    {"DriveActivity", kDriveActivityJson, kDriveActivityLen},
    {"FolderOpen", kFolderOpenJson, kFolderOpenLen},
};
inline constexpr int kGlyphCount = 9;

}  // namespace stillwater::ui::kit::lottie
