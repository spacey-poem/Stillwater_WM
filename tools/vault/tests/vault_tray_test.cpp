// The vault's tray icon as the bar sees it: the bar's own StatusNotifierWatcher (sni_watcher) and
// dbusmenu client (dbusmenu) against vault::Tray, on a private session bus:
//   dbus-run-session -- vault_tray_test [picture.ppm]
#include "services/dbusmenu.hpp"
#include "services/sni_watcher.hpp"
#include "tray.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <poll.h>
#include <string>
#include <thread>

using namespace stillwater::svc;

static int fails = 0;
#define CHECK(c)                                                                \
    do {                                                                        \
        if (!(c)) {                                                             \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);             \
            ++fails;                                                            \
        }                                                                       \
    } while (0)

template <class F>
static bool waitFor(F f, int ms = 5000) {
    for (int t = 0; t < ms; t += 20) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

int main(int argc, char **argv) {
    // The pictures, whatever the bus: the right size, not blank, different as it fills.
    vault::TrayState s;
    s.name = "Vault";
    s.uploading = 3;
    s.total = 1000;
    s.sent = 250;
    const std::string quarter = vault::Tray::pixmap(48, s);
    CHECK(quarter.size() == 48u * 48 * 4);
    s.sent = 750;
    CHECK(vault::Tray::pixmap(48, s) != quarter);
    s.mounted = false;
    CHECK(vault::Tray::pixmap(48, s) != quarter);
    CHECK(vault::Tray::statusLine(s).find("Uploading 3 files") != std::string::npos);
    CHECK(vault::Tray::statusLine(s).rfind("Locked", 0) == 0);
    if (argc > 1) {
        // Four states side by side, for a look (PPM over grey).
        const int n = 64;
        vault::TrayState states[4];
        states[0].name = states[1].name = states[2].name = states[3].name = "Vault";
        states[1].uploading = 2, states[1].total = 100, states[1].sent = 30;
        states[2].uploading = 1, states[2].total = 100, states[2].sent = 80, states[2].mounted = false;
        states[3].mounted = false;
        std::ofstream f(argv[1], std::ios::binary);
        f << "P6\n" << n * 4 << ' ' << n << "\n255\n";
        std::string px[4];
        for (int i = 0; i < 4; ++i) px[i] = vault::Tray::pixmap(n, states[i]);
        for (int y = 0; y < n; ++y)
            for (int i = 0; i < 4; ++i)
                for (int x = 0; x < n; ++x) {
                    const unsigned char *p = reinterpret_cast<const unsigned char *>(px[i].data()) + (y * n + x) * 4;
                    const double a = p[0] / 255.0;
                    for (int c = 1; c <= 3; ++c) f.put(char(p[c] * a + 128 * (1 - a)));
                }
    }

    SniWatcher watcher;
    if (!watcher.start()) {
        std::printf("no session bus: skipped the bus half\n");
        return fails ? 1 : 0;
    }
    waitFor([&] { return watcher.registered(); });

    std::atomic<int> opened{0}, locked{0};
    vault::Tray tray([&] { ++opened; }, [&] { ++locked; });
    vault::TrayState st;
    st.name = "Vault";
    st.uploading = 2;
    st.total = 2000;
    st.sent = 500;
    CHECK(tray.start(st));

    std::vector<SniItem> items;
    auto item = [&]() -> const SniItem * {
        std::vector<SniItem> got;
        if (watcher.take(got)) items = got;
        for (const SniItem &i : items)
            if (i.id == "stillwater-vault" && i.ready) return &i;
        return nullptr;
    };
    CHECK(waitFor([&] { return item() != nullptr; }));
    if (const SniItem *i = item()) {
        CHECK(i->title == "Vault");
        CHECK(i->status == "Active");
        CHECK(i->iconName.empty());
        CHECK(i->iconPixmap.size() == 2 && i->iconPixmap[0].valid() && i->iconPixmap[1].width == 48);
        CHECK(i->toolTipTitle == "Vault");
        CHECK(i->toolTipBody.find("Uploading 2 files") != std::string::npos && i->toolTipBody.find("25%") != std::string::npos);
        CHECK(i->menuPath == "/MenuBar");
        CHECK(!i->itemIsMenu);

        // A left click: Open.
        watcher.activate(i->key, 0, 0);
        CHECK(waitFor([&] { return opened == 1; }));

        // The menu, through the bar's dbusmenu client.
        DbusMenu menu;
        CHECK(menu.start());
        menu.target(i->service, i->menuPath);
        MenuTree tree;
        int requested = -1;
        CHECK(waitFor([&] {
            MenuTree t;
            if (menu.take(t, requested)) tree = t;
            return tree.available && tree.menus.size() == 3;
        }));
        // (the bar shows a menu's top level without separators or hidden items)
        if (tree.menus.size() == 3) {
            CHECK(tree.menus[0].label == "Open Vault" && tree.menus[0].enabled);
            CHECK(tree.menus[1].label.find("Uploading 2 files") != std::string::npos && !tree.menus[1].enabled);
            CHECK(tree.menus[2].label == "Lock");
            menu.activate(tree.menus[2].id);
            CHECK(waitFor([&] { return locked == 1; }));
        }

        // Done uploading and locked: the tooltip and the menu follow.
        st.uploading = 0;
        st.total = st.sent = 0;
        st.mounted = false;
        tray.update(st);
        CHECK(waitFor([&] {
            const SniItem *n = item();
            return n && n->toolTipBody == "Locked";
        }));
        CHECK(waitFor([&] {
            MenuTree t;
            if (menu.take(t, requested)) tree = t;
            return tree.menus.size() == 1 && tree.menus[0].label == "Locked";
        }));
        menu.stop();
    }

    // Gone with the process (its name goes off the bus).
    tray.stop();
    CHECK(waitFor([&] { return item() == nullptr; }));
    watcher.stop();
    std::printf(fails ? "%d failed\n" : "vault_tray_test: all passed\n", fails);
    return fails ? 1 : 0;
}
