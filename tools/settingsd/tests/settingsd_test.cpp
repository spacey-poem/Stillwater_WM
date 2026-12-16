// Unit tests for the daemon's pure parts: the line escaping, the in-place
// INI/env editing, the store (files, outside edits through inotify,
// listeners), the energy model's fit, QSettings' @Variant values and the
// settings timers (fake clock).
#include "conf_file.hpp"
#include "loop.hpp"
#include "store.hpp"
#include "qvariant.hpp"
#include "svc/energy_model.hpp"
#include "svc/timezone_guess.hpp"
#include "timer_engine.hpp"
#include "util.hpp"
#include "wire.hpp"

#include <cmath>
#include <ctime>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <unistd.h>

using namespace settingsd;

namespace {
int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

void testWire() {
    CHECK(wire::word("a b\\c\nd") == "a\\sb\\\\c\\nd");
    CHECK(wire::unescape(wire::word("a b\\c\nd")) == "a b\\c\nd");
    CHECK(wire::word("") == "\\0");
    CHECK(wire::unescape("\\0").empty());
    auto a = wire::split("SET telemetry Sounds/enabled  some value here", 3, true);
    CHECK(a.size() == 4);
    CHECK(a[0] == "SET" && a[1] == "telemetry" && a[2] == "Sounds/enabled");
    CHECK(a[3] == " some value here");  // one separator eaten, the rest kept
    auto b = wire::split("GET telemetry", 3, false);
    CHECK(b.size() == 2);
    auto c = wire::split("DO sound play", 3, true);
    CHECK(c.size() == 4 && c[3].empty());
    CHECK(wire::split("SET a\\sb k v\\nw", 3, true)[1] == "a b");
    CHECK(wire::split("SET a\\sb k v\\nw", 3, true)[3] == "v\nw");
}

void testIni() {
    ConfFile f(ConfFile::Ini);
    f.parse("[General]\ntop=1\n\n[Sounds]\nenabled=true\n; a comment\nvolumeFeedback=false\n\n[Frame]\nradius=12\nSub\\key=x\n");
    CHECK(f.values().at("top") == "1");
    CHECK(f.values().at("Sounds/enabled") == "true");
    CHECK(f.values().at("Frame/Sub/key") == "x");
    f.set("Sounds/enabled", "false");
    f.set("Sounds/newKey", "7");
    f.set("Frame/Sub/other", "y");
    f.set("Brand/new", "z");
    f.set("bare", "b");
    const std::string t = f.text();
    CHECK(t.find("enabled=false") != std::string::npos);
    CHECK(t.find("; a comment") != std::string::npos);
    CHECK(t.find("volumeFeedback=false\nnewKey=7") != std::string::npos);
    CHECK(t.find("Sub\\other=y") != std::string::npos);
    CHECK(t.find("\n[Brand]\nnew=z\n") != std::string::npos);
    CHECK(t.find("top=1\nbare=b") != std::string::npos);
    ConfFile g(ConfFile::Ini);
    g.parse(t);
    CHECK(g.values() == f.values());
    CHECK(g.remove("Sounds/newKey"));
    CHECK(g.text().find("newKey") == std::string::npos);
    CHECK(!g.validKey("a[b"));
    CHECK(!g.validKey("/a"));
    CHECK(g.validKey("Section/key"));

    // A file with no [General] header: a bare key goes before the first section.
    ConfFile h(ConfFile::Ini);
    h.parse("[AppLaunchCounts]\nfoo.desktop=3\n");
    h.set("plain", "1");
    CHECK(h.text().find("[General]\nplain=1") != std::string::npos);
}

void testEnv() {
    ConfFile f(ConfFile::Env);
    f.parse("# header\nMYSHELL_DIM_TIMEOUT=120\nMYSHELL_LOCK_TIMEOUT=300\n");
    CHECK(f.values().at("MYSHELL_DIM_TIMEOUT") == "120");
    f.set("MYSHELL_DIM_TIMEOUT", "60");
    f.set("MYSHELL_NEW", "1");
    CHECK(f.text() == "# header\nMYSHELL_DIM_TIMEOUT=60\nMYSHELL_LOCK_TIMEOUT=300\nMYSHELL_NEW=1\n");
    CHECK(!f.validKey("A B"));
}

void testStore() {
    char tmpl[] = "/tmp/settingsd-test-XXXXXX";
    const std::string dir = ::mkdtemp(tmpl);
    const std::string ini = dir + "/T.conf", env = dir + "/p.conf";
    writeAtomic(ini, "[Sounds]\nenabled=true\n");
    Loop loop;
    Store s(loop);
    s.add("t", ini, ConfFile::Ini);
    s.add("p", env, ConfFile::Env);
    CHECK(s.getBool("t", "Sounds/enabled", false));
    std::vector<std::string> seen;
    s.listen([&](const std::string &d, const std::string &k, const std::string *v) {
        seen.push_back(d + ":" + k + "=" + (v ? *v : "<removed>"));
    });
    std::string err;
    CHECK(s.set("t", "Sounds/enabled", "false", &err));
    CHECK(seen.size() == 1 && seen[0] == "t:Sounds/enabled=false");
    CHECK(s.set("p", "MYSHELL_X", "5", &err));
    CHECK(readLine(env) == "MYSHELL_X=5");
    CHECK(!s.set("t", "bad[key", "1", &err));
    CHECK(!s.set("nope", "k", "1", &err) && err == "no such domain");

    // An outside edit arrives through inotify after the settle delay.
    seen.clear();
    writeAtomic(ini, "[Sounds]\nenabled=false\nvolumeFeedback=true\n");
    loop.timer(400, [&] { loop.quit(); });
    loop.run();
    CHECK(seen.size() == 1 && seen[0] == "t:Sounds/volumeFeedback=true");

    // A set keeps another writer's change made since our last read.
    std::string text;
    readFile(ini, text);
    writeAtomic(ini, text + "[Other]\nx=1\n");
    CHECK(s.set("t", "Sounds/enabled", "true", &err));
    readFile(ini, text);
    CHECK(text.find("x=1") != std::string::npos && text.find("enabled=true") != std::string::npos);
    CHECK(s.unset("t", "Other/x", &err));
    CHECK(!s.get("t", "Other/x"));

    std::system(("rm -rf " + dir).c_str());
}

void testModel() {
    EnergyModel m("");  // not persisted
    CHECK(std::abs(m.regulator() - 1.2) < 1e-9);
    CHECK(!m.screenModelled());
    // Synthetic minutes from a known truth; the fit should move toward it.
    const double truth[4] = {1.35, 0.02, 1.2, 0.6};
    unsigned seed = 1;
    for (int i = 0; i < 600; ++i) {
        seed = seed * 1103515245u + 12345u;
        const double pkg = 1.0 + (seed % 1000) / 200.0;
        const double on = (i % 11 == 0) ? 0.0 : 1.0;
        const double br = on * (10 + (seed / 7 % 90));
        const double bat = truth[0] * pkg + on * truth[2] + truth[1] * br + truth[3];
        m.observe(pkg, on, br, bat);
    }
    CHECK(std::abs(m.learned()[0] - truth[0]) < 0.05);
    CHECK(std::abs(m.learned()[3] - truth[3]) < 0.3);
    CHECK(m.samples() == 600);
    CHECK(m.screenModelled());
    CHECK(!m.observe(1.0, 1.0, 50, 100.0));  // an outlier is refused
    m.adoptLearned();
    CHECK(m.mode() == "manual" && std::abs(m.regulator() - m.learned()[0]) < 1e-12);
    m.setManual(9, -1, 2, 3);  // clamped
    CHECK(m.manual()[0] == 1.8 && m.manual()[1] == 0.0);
}


void testQVariant() {
    // What Qt 6 wrote for a QVariantMap {"google-chrome.desktop": "new"}
    // (TelemetryService.conf): the escaping, \0 runs, \x before a hex digit.
    const std::string qt = "@Variant(\\0\\0\\0\\b\\0\\0\\0\\x1\\0\\0\\0*\\0g\\0o\\0o\\0g\\0l\\0\\x65\\0-\\0\\x63\\0h\\0r\\0o\\0m\\0\\x65"
                           "\\0.\\0\\x64\\0\\x65\\0s\\0k\\0t\\0o\\0p\\0\\0\\0\\n\\0\\0\\0\\x6\\0n\\0\\x65\\0w)";
    std::string bytes;
    CHECK(qv::unescape(qt, bytes));
    CHECK(bytes.size() > 20 && bytes.compare(0, 9, "@Variant(") == 0 && bytes[9] == 0 && bytes[12] == 8);
    std::map<std::string, int> m;
    CHECK(qv::decodeIntMap(qt, m) && m.size() == 1 && m.count("google-chrome.desktop"));
    CHECK(qv::escape(bytes) == qt);  // the same text Qt wrote

    // Ints that hold ',' (300 = 0x12c), '=' and high bytes: quoted, escaped, back.
    const std::map<std::string, int> idle = {{"dim", 120}, {"lock", 300}, {"dpms", 61}, {"suspend", 900}, {"neg", -1}};
    const std::string enc = qv::encodeIntMap(idle);
    CHECK(enc.front() == '"' && enc.back() == '"');
    std::map<std::string, int> back;
    CHECK(qv::decodeIntMap(enc, back) && back == idle);
    CHECK(!qv::decodeIntMap("42", back));
    std::string plain;
    CHECK(qv::unescape("\"a, b\"", plain) && plain == "a, b");
}

int64_t localMs(int y, int mo, int d, int h, int mi) {
    std::tm tm{};
    tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = h, tm.tm_min = mi, tm.tm_isdst = -1;
    return int64_t(std::mktime(&tm)) * 1000;
}

void testTimers() {
    // Julian days as QDate counts them (the Qt shell's lastRunDay for
    // Sunday 2026-11-15 was 2461360); Julian day % 7 == 0 is a Monday.
    CHECK(TimerEngine::julianDay(localMs(2026, 11, 15, 7, 0)) == 2461360);
    CHECK(2461360 % 7 == 6);
    CHECK(TimerEngine::daysLabel(31) == "Weekdays" && TimerEngine::daysLabel(5) == "Mon, Wed");
    CHECK(TimerEngine::clockLabel(18 * 60 + 5) == "18:05" && TimerEngine::clockLabel(1440 + 30) == "00:30");

    char tmpl[] = "/tmp/sdtimers-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    const std::string path = dir + "/SettingsTimers.conf";
    int64_t clock = localMs(2026, 11, 16, 12, 0);  // a Monday
    int dark = 0, dim = 120, lock = 300, dpms = 330, suspend = 900;
    std::optional<int> darkKnown = 0;
    int changes = 0;

    auto make = [&](TimerEngine &e) {
        e.setClock([&] { return clock; });
        e.onChanged([&] { ++changes; });
        TimerSetting d{"darkMode", "Dark mode", "Appearance", "dark_mode", "", {{1, "Dark"}, {0, "Light"}}, {}, {}, {}, {}};
        d.get = [&]() -> std::optional<int> { return darkKnown ? std::optional<int>(dark) : std::nullopt; };
        d.set = [&](int v) { dark = v; };
        e.addSetting(d);
        TimerSetting t{"dimTimeout", "Screen dim", "Power", "x", "", {{0, "Never"}}, {}, {}, {}, {}};
        t.get = [&]() -> std::optional<int> { return dim; };
        t.set = [&](int v) { dim = v; };
        e.addSetting(t);
        TimerSetting a{"stayAwake", "Stay awake", "Power", "coffee", "", {{1, "On"}, {0, "Off"}}, {}, {}, {}, {}};
        a.get = [&]() -> std::optional<int> { return dim == 0 && lock == 0 && dpms == 0 && suspend == 0; };
        a.set = [&](int v) { dim = lock = dpms = suspend = v ? 0 : 100; };
        a.snapshot = [&] { TimerRestore r; r.isMap = true; r.parts = {{"dim", dim}, {"lock", lock}, {"dpms", dpms}, {"suspend", suspend}}; return r; };
        a.restore = [&](const TimerRestore &r, int) {
            dim = dim == 0 ? r.parts.at("dim") : dim, lock = r.parts.at("lock"), dpms = r.parts.at("dpms"), suspend = r.parts.at("suspend");
        };
        e.addSetting(a);
    };

    {
        TimerEngine e(path);
        make(e);
        // Start: applies now, restores at the end.
        const std::string id = e.start("darkMode", 1, clock + 3600000);
        CHECK(!id.empty() && dark == 1 && changes > 0);
        CHECK(e.start("nope", 1, clock + 1000).empty());
        CHECK(e.start("darkMode", 1, clock - 1).empty());
        CHECK(e.timerForKey("darkMode")->restore.value == 0);
        // A second timer on the same setting keeps the first one's restore value.
        CHECK(e.start("darkMode", 1, clock + 7200000) == id && e.timers().size() == 1);
        CHECK(e.timerForKey("darkMode")->restore.value == 0);
        // Enforce: the value the timer set is back in place (the compositor came back
        // with another one), unknown ones are set too, other keys are left alone.
        dark = 0;
        e.enforce("dimTimeout");
        CHECK(dark == 0);
        e.enforce();
        CHECK(dark == 1);
        darkKnown.reset(), dark = 0;
        e.enforce("darkMode");
        CHECK(dark == 1);
        darkKnown = 0;
        CHECK(e.nextWakeInMs() == TimerEngine::kMaxCheckMs);
        clock += 7200000;
        // Unknown value (compositor away): the timer waits.
        darkKnown.reset();
        e.tick();
        CHECK(e.timers().size() == 1 && e.nextWakeInMs() == 2000);
        darkKnown = 1;
        e.tick();
        CHECK(e.timers().empty() && dark == 0);

        // Changed by hand meanwhile: that choice wins.
        e.start("dimTimeout", 0, clock + 60000);
        CHECK(dim == 0);
        dim = 600;
        clock += 60000;
        e.tick();
        CHECK(dim == 600);

        // Cancel restores, keep doesn't.
        e.start("dimTimeout", 30, clock + 60000);
        CHECK(e.cancel("dimTimeout") && dim == 600);
        e.start("dimTimeout", 30, clock + 60000);
        CHECK(e.keep("dimTimeout") && dim == 30);

        // A composite snapshot survives the file (an @Variant map).
        dim = 120;
        e.start("stayAwake", 1, clock + 60000);
        CHECK(dim == 0 && lock == 0);
    }
    {
        TimerEngine e(path);
        make(e);
        e.load();
        CHECK(e.timers().size() == 1 && e.timers()[0].restore.isMap && e.timers()[0].restore.parts.at("dim") == 120);
        CHECK(e.restoreLabel(e.timers()[0]) == "Off");
        clock += 60000;
        e.tick();
        CHECK(e.timers().empty() && dim == 120 && lock == 300 && suspend == 900);

        // A schedule whose window is open now starts at once and ends at its end.
        dark = 0;
        const int64_t base = localMs(2026, 11, 16, 12, 0);
        clock = base;
        const std::string sid = e.addSchedule("darkMode", 1, 127, 11 * 60, 120);  // 11:00 – 13:00
        CHECK(!sid.empty() && dark == 1 && e.timers().size() == 1);
        CHECK(e.timers()[0].endMs == localMs(2026, 11, 16, 13, 0) && e.timers()[0].scheduleId == sid);
        CHECK(e.addSchedule("darkMode", 1, 0, 0, 10).empty());  // no days
        clock = localMs(2026, 11, 16, 13, 0);
        e.tick();
        CHECK(dark == 0 && e.timers().empty());
        // Same day again: already ran.
        clock = localMs(2026, 11, 16, 12, 30);
        e.tick();
        CHECK(dark == 0);
        // Next day's window, skipped.
        CHECK(e.skipNext(sid));
        CHECK(e.schedules()[0].skipDay == TimerEngine::julianDay(localMs(2026, 11, 17, 11, 0)));
        clock = localMs(2026, 11, 17, 11, 30);
        e.tick();
        CHECK(dark == 0);
        // Weekdays only: Saturday doesn't run; a window past midnight is joined the next day.
        CHECK(e.updateSchedule(sid, 1, 31, 23 * 60, 120));  // Mon–Fri 23:00 – 01:00
        clock = localMs(2026, 11, 21, 23, 30);  // Saturday
        e.tick();
        CHECK(dark == 0);
        clock = localMs(2026, 11, 21, 0, 30);  // Saturday 00:30: Friday's window still open
        e.tick();
        CHECK(dark == 1 && e.timers().size() == 1 && e.timers()[0].endMs == localMs(2026, 11, 21, 1, 0));
        // Pausing ends the run it started.
        CHECK(e.setScheduleEnabled(sid, false) && dark == 0 && e.timers().empty());
        CHECK(e.nextStart(e.schedules()[0], clock) == 0);
        CHECK(e.setScheduleEnabled(sid, true));
        CHECK(e.nextStart(e.schedules()[0], clock) == localMs(2026, 11, 23, 23, 0));  // next Monday
        CHECK(e.runNow(sid) && dark == 1 && e.timers()[0].endMs == clock + 120 * 60000);
        CHECK(e.removeSchedule(sid) && e.schedules().empty() && e.timers()[0].scheduleId.empty());
        const std::string state = e.stateJson();
        CHECK(state.find("\"catalog\":[") != std::string::npos && state.find("\"restoreLabel\":\"Light\"") != std::string::npos);
    }
    // The file reads back as Qt wrote it (the user's own schedule).
    writeAtomic(path, "[Schedules]\n1\\days=127\n1\\durationMin=660\n1\\enabled=true\n1\\id=aa63bfe9\n1\\key=darkMode\n"
                      "1\\lastRunDay=2461360\n1\\skipDay=0\n1\\startMin=420\n1\\value=0\nsize=1\n\n[Timers]\nsize=0\n");
    {
        TimerEngine e(path);
        make(e);
        e.load();
        CHECK(e.schedules().size() == 1 && e.schedules()[0].id == "aa63bfe9" && e.schedules()[0].startMin == 420 &&
              e.schedules()[0].durationMin == 660 && e.schedules()[0].lastRunDay == 2461360);
        CHECK(e.save());
        std::string text;
        readFile(path, text);
        CHECK(text.find("1\\id=aa63bfe9\n") != std::string::npos && text.find("[Timers]\nsize=0\n") != std::string::npos);
    }
    unlink(path.c_str());
    rmdir(dir.c_str());
}

void testTimezone() {
    CHECK(tz::unset("") && tz::unset("UTC") && tz::unset("Etc/UTC") && !tz::unset("Asia/Kolkata") && !tz::unset("Europe/London"));
    CHECK(tz::fromReply("{\"city\": null, \"time_zone\": \"Asia/Kolkata\", \"x\": 1}") == "Asia/Kolkata");
    CHECK(tz::fromReply("<Response><Status>OK</Status><TimeZone>America/Argentina/Buenos_Aires</TimeZone></Response>") ==
          "America/Argentina/Buenos_Aires");
    CHECK(tz::fromReply("{\"time_zone\": null}").empty() && tz::fromReply("").empty() && tz::fromReply("<TimeZone>").empty());
    CHECK(tz::fromReply("{\"time_zone\": \"../../etc/passwd\"}").empty() && tz::fromReply("{\"time_zone\": \"/etc/x\"}").empty());
    CHECK(tz::fromReply("{\"time_zone\": \"Asia/Kol kata\"}").empty() && tz::fromReply("{\"time_zone\": \"Etc/UTC\"}").empty());
    CHECK(tz::pretty("America/Argentina/Buenos_Aires") == "Buenos Aires (America)" && tz::pretty("UTC") == "UTC");
}

}  // namespace

int main() {
    testWire();
    testIni();
    testEnv();
    testStore();
    testModel();
    testQVariant();
    testTimers();
    testTimezone();
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("settingsd tests passed\n");
    return 0;
}
