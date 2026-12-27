// The timer card's rules (shell_ui/popouts/timer_rules.hpp): a typed end, a typed repeating window.
// Run: timer_rules_test.
#undef NDEBUG  // the asserts are the test
#include "shell_ui/popouts/timer_rules.hpp"

#include <cassert>
#include <cstdio>

using namespace stillwater::ui::timerrules;

namespace {
Repeat window(const char *s) {
    Repeat r;
    const bool ok = parseRepeat(s, r);
    if (!ok) std::fprintf(stderr, "not a window: %s\n", s);
    assert(ok);
    return r;
}
bool notWindow(const char *s) {
    Repeat r;
    return !parseRepeat(s, r);
}
}  // namespace

int main() {
    const int64_t now = 1763280000000;  // any instant
    assert(parseEnd("", now) == now + 3600000);
    assert(parseEnd("45m", now) == now + 45 * 60000);
    assert(parseEnd("1h30", now) == now + 90 * 60000);
    assert(parseEnd("in 2 hours", now) == now + 120 * 60000);
    assert(parseEnd("nonsense", now) == -1);
    assert(parseEnd("18:00", now) > now && parseEnd("18:00", now) <= now + 86400000);

    Repeat r = window("weekdays 9-17");
    assert(r.days == 31 && r.startMin == 540 && r.endMin == 1020 && r.durationMin() == 480);
    r = window("daily 22:00-7:00");
    assert(r.days == 127 && r.startMin == 1320 && r.endMin == 420 && r.durationMin() == 540);
    r = window("7:00-18:00");  // no days: every day
    assert(r.days == 127 && r.durationMin() == 660);
    r = window("mon wed fri 7am to 9am");
    assert(r.days == (1 | 4 | 16) && r.startMin == 420 && r.endMin == 540);
    r = window("sat-sun from 10 to 14");
    assert(r.days == 96 && r.startMin == 600);
    r = window("9-5");  // the afternoon
    assert(r.endMin == 1020);
    r = window("fri-mon 1-2");  // wraps the week
    assert(r.days == (16 | 32 | 64 | 1));
    r = window("mon to fri 8:30-12");
    assert(r.days == 31 && r.startMin == 510 && r.endMin == 720);
    r = window("every day 07:00 – 18:00");
    assert(r.days == 127 && r.startMin == 420);
    r = window("tue,thu 6pm-10pm");
    assert(r.days == (2 | 8) && r.startMin == 1080 && r.endMin == 1320);

    // Once ends, not windows.
    assert(notWindow("18:00") && notWindow("2h") && notWindow("in 2 hours") && notWindow(""));
    std::string why;
    Repeat x;
    assert(!parseRepeat("weekdays", x, &why) && !why.empty());
    assert(!parseRepeat("10-10", x, &why));

    assert(daysLabel(127) == "Every day" && daysLabel(31) == "Weekdays" && daysLabel(96) == "Weekends");
    assert(daysLabel(1 | 4) == "Mon, Wed");
    assert(clockText(420) == "07:00" && clockText(1439) == "23:59");
    std::puts("timer rules tests passed");
    return 0;
}
