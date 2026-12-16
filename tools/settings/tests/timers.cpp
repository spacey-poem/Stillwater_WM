// The settings timers' state as the daemon sends it → what the pages show.
#include "settingsd_client.hpp"

#include <cassert>
#include <cstdio>

int main() {
    using namespace settings;
    TimersState empty;
    const TimerSlot off = timerSlot(empty, "darkMode");
    assert(!off.available && !off.active && !off.note.empty());

    const std::string json = R"({"timers":[{"id":"a1b2c3d4","key":"darkMode","name":"Dark mode","icon":"dark_mode",
        "category":"Appearance","value":1,"valueLabel":"Dark","restoreLabel":"Light","startMs":1000,"endMs":2000,
        "endLabel":"18:00","scheduleId":""}],
      "schedules":[{"id":"aa63bfe9","key":"darkMode","name":"Dark mode","icon":"dark_mode","value":0,"valueLabel":"Light",
        "days":127,"startMin":420,"durationMin":660,"enabled":true,"active":false,"skipped":true,"nextMs":0,
        "nextLabel":"Next 07:00","summary":"Every day 07:00 – 18:00","lastRunDay":2461360,"skipDay":0}],
      "catalog":[{"key":"darkMode","name":"Dark mode","category":"Appearance","icon":"dark_mode","description":"x",
        "options":[{"value":1,"label":"Dark"},{"value":0,"label":"Light"}],"current":1,"currentLabel":"Dark","suggested":0,
        "timerId":"a1b2c3d4"},
        {"key":"dimTimeout","name":"Screen dim","category":"Power","icon":"brightness_low","description":"y",
        "options":[{"value":0,"label":"Never"}],"current":null,"currentLabel":"","suggested":0,"timerId":""}]})";
    TimersState s;
    assert(parseTimersState(json, s));
    assert(s.connected && s.catalog.size() == 2 && s.timers.size() == 1 && s.schedules.size() == 1);
    assert(s.setting("darkMode")->current == 1 && !s.setting("dimTimeout")->current);
    assert(s.setting("dimTimeout")->label(90) == "1m 30s" && s.setting("dimTimeout")->label(0) == "Never");
    assert(s.schedules[0].skipped && s.schedules[0].durationMin == 660 && s.schedules[0].summary.find("07:00") != std::string::npos);
    assert(s.timers[0].endMs == 2000);

    const TimerSlot dark = timerSlot(s, "darkMode");
    assert(dark.available && dark.active && dark.badgeText == "Until 18:00");
    assert(dark.note == "Dark until 18:00, then Light");
    const TimerSlot dim = timerSlot(s, "dimTimeout");
    assert(dim.available && !dim.active);
    assert(!timerSlot(s, "nope").available);

    assert(!parseTimersState("not json", s) && s.connected);  // a bad line leaves the state alone

    SoundState snd;
    assert(parseSoundState(R"({"enabled":false,"volumeFeedback":true,"notificationSounds":false,"notificationSound":"bell","theme":"ocean","player":"/usr/bin/pw-play","headsetSinglePressAction":2,"headsetDoubleClickAction":1,"headsetLongPressAction":0})", snd));
    assert(snd.connected && !snd.enabled && snd.volumeFeedback && !snd.notificationSounds);
    assert(snd.notificationSound == "bell" && snd.theme == "ocean" && snd.player == "/usr/bin/pw-play");
    assert(snd.headsetSinglePressAction == 2 && snd.headsetDoubleClickAction == 1 && snd.headsetLongPressAction == 0);
    assert(!parseSoundState("bad", snd) && snd.connected);

    std::puts("settings timers tests passed");
    return 0;
}
