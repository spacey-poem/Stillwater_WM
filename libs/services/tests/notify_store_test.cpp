// NotifyStore: the list, its file, and the [Notifications] settings keys.
#include "services/notify_store.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

using namespace stillwater::svc;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

int main() {
    char dir[] = "/tmp/notify_store_XXXXXX";
    if (!mkdtemp(dir)) return 2;
    const std::string ini = std::string(dir) + "/t.conf";
    { std::ofstream(ini) << "[Dock]\npinnedApps=a,b\n\n[Other]\nx=1\n"; }
    {
        NotifyStore s(dir, ini);
        s.load();
        CHECK(s.settings().banners && !s.settings().dnd && s.settings().bannerTimeout == 5);
        Note n; n.id = 1001; n.appName = "App"; n.summary = "Hi \"q\"\n2"; n.body = "<b>x</b> &amp; y"; n.actions = {{"default", "Open"}, {"a", "A"}};
        Arrival a = s.add(n, "", 1700000000000);
        CHECK(!a.replaced && a.banner && a.sound);
        n.summary = "Hi again";
        a = s.add(n, "", 1700000000500);
        CHECK(a.replaced && !a.sound && s.items().size() == 1);
        s.setDnd(true);
        n.id = 1002; n.urgency = 0;
        CHECK(!s.add(n, "", 1).banner);
        n.id = 1003; n.urgency = 2;
        CHECK(s.add(n, "", 2).banner);
        s.setBannerTimeout(99);
        CHECK(s.settings().bannerTimeout == 30);
        CHECK(s.unreadCount() == 3);
        s.markRead(1001);
        CHECK(s.unreadCount() == 2);
        n.id = 1004; n.transient = true;
        s.add(n, "", 3);
        CHECK(!s.find(1004));
    }
    {
        NotifyStore s(dir, ini);
        s.load();
        CHECK(s.items().size() == 3 && s.lastId() == 1003);
        CHECK(s.items()[2].note.summary == "Hi again" && s.items()[2].note.actions.size() == 2 && !s.items()[2].unread);
        CHECK(s.settings().dnd && s.settings().bannerTimeout == 30);
        s.remove(1002);
        CHECK(s.items().size() == 2);
    }
    std::stringstream ss; ss << std::ifstream(ini).rdbuf();
    CHECK(ss.str().find("pinnedApps=a,b") != std::string::npos && ss.str().find("[Notifications]") != std::string::npos);
    CHECK(NotifyStore::plainBody("<b>x</b> &amp; y<br/>z") == "x & y\nz");

    // Per-app history and popup suppression.
    {
        NotifyStore s(dir, ini);
        s.load();
        s.setDnd(false);
        CHECK(s.apps().size() == 1 && s.apps()[0].id == "App" && !s.apps()[0].suppressPopup);

        Note d; d.id = 1010; d.appName = "Discord"; d.desktopEntry = "discord"; d.summary = "Ping";
        Arrival a = s.add(d, "", 1700000001000);
        CHECK(a.banner && s.apps().size() == 2);

        // Toggle suppression from a separate store instance (like stillwater-settings does).
        {
            NotifyStore other(dir, ini);
            other.load();
            CHECK(other.setPopupSuppressed("discord", true));
        }

        // Next notification from Discord: no popup banner, but still in items() for the popout widget.
        Note d2; d2.id = 1011; d2.appName = "Discord"; d2.desktopEntry = "discord"; d2.summary = "Ping 2"; d2.transient = true;
        a = s.add(d2, "", 1700000002000);
        CHECK(!a.banner);
        CHECK(s.find(1011) != nullptr);

        // Other apps still show banners.
        Note f; f.id = 1012; f.appName = "Files"; f.summary = "Done";
        CHECK(s.add(f, "", 1700000003000).banner);

        // Clear all notifications: app history remains.
        s.clearAll();
        CHECK(s.items().empty() && s.apps().size() == 3);
        CHECK(s.forgetApp("Files") && s.apps().size() == 2);
    }
    {
        NotifyStore s(dir, ini);
        s.load();
        CHECK(s.apps().size() == 2 && s.isPopupSuppressed("discord") && !s.isPopupSuppressed("App"));
    }

    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails;
}
