// End-to-end test for SniWatcher against a mock StatusNotifierItem on D-Bus.
#include "services/sni_watcher.hpp"

#include <systemd/sd-bus.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace stillwater::svc;

static int fails = 0;
#define CHECK(c)                                                                       \
    do {                                                                               \
        if (!(c)) {                                                                    \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                    \
            ++fails;                                                                   \
        }                                                                              \
    } while (0)

struct MockItem {
    std::string id = "mock-tray";
    std::string title = "Mock Tray";
    std::string status = "Active";
    std::string iconName = "network-wireless";
    std::string menuPath = "/MenuBar";
    int activated = 0;
    int secondary = 0;
    int scrolled = 0;

    static int getProp(sd_bus *, const char *, const char *, const char *prop,
                       sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<MockItem *>(ud);
        if (!std::strcmp(prop, "Id")) return sd_bus_message_append_basic(reply, 's', self->id.c_str());
        if (!std::strcmp(prop, "Title")) return sd_bus_message_append_basic(reply, 's', self->title.c_str());
        if (!std::strcmp(prop, "Category")) return sd_bus_message_append_basic(reply, 's', "ApplicationStatus");
        if (!std::strcmp(prop, "Status")) return sd_bus_message_append_basic(reply, 's', self->status.c_str());
        if (!std::strcmp(prop, "IconName")) return sd_bus_message_append_basic(reply, 's', self->iconName.c_str());
        if (!std::strcmp(prop, "AttentionIconName")) return sd_bus_message_append_basic(reply, 's', "");
        if (!std::strcmp(prop, "OverlayIconName")) return sd_bus_message_append_basic(reply, 's', "");
        if (!std::strcmp(prop, "IconThemePath")) return sd_bus_message_append_basic(reply, 's', "");
        if (!std::strcmp(prop, "Menu")) return sd_bus_message_append_basic(reply, 'o', self->menuPath.c_str());
        if (!std::strcmp(prop, "ItemIsMenu")) {
            int b = 0;
            return sd_bus_message_append_basic(reply, 'b', &b);
        }
        if (!std::strcmp(prop, "IconPixmap") || !std::strcmp(prop, "AttentionIconPixmap")) {
            sd_bus_message_open_container(reply, 'a', "(iiay)");
            if (!std::strcmp(prop, "IconPixmap")) {
                sd_bus_message_open_container(reply, 'r', "iiay");
                sd_bus_message_append(reply, "ii", 2, 2);
                const uint8_t px[16] = {255, 10, 20, 30, 255, 10, 20, 30, 255, 10, 20, 30, 255, 10, 20, 30};
                sd_bus_message_append_array(reply, 'y', px, sizeof(px));
                sd_bus_message_close_container(reply);
            }
            sd_bus_message_close_container(reply);
            return 1;
        }
        return 0;
    }

    static int onActivate(sd_bus_message *m, void *ud, sd_bus_error *) {
        static_cast<MockItem *>(ud)->activated++;
        return sd_bus_reply_method_return(m, "");
    }
    static int onSecondary(sd_bus_message *m, void *ud, sd_bus_error *) {
        static_cast<MockItem *>(ud)->secondary++;
        return sd_bus_reply_method_return(m, "");
    }
    static int onScroll(sd_bus_message *m, void *ud, sd_bus_error *) {
        int32_t d = 0;
        const char *o = nullptr;
        sd_bus_message_read(m, "is", &d, &o);
        static_cast<MockItem *>(ud)->scrolled += d;
        return sd_bus_reply_method_return(m, "");
    }
};

static const sd_bus_vtable kItemVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Activate", "ii", "", MockItem::onActivate, 0),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", MockItem::onSecondary, 0),
    SD_BUS_METHOD("Scroll", "is", "", MockItem::onScroll, 0),
    SD_BUS_PROPERTY("Id", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Title", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Category", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconName", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("AttentionIconName", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("OverlayIconName", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconThemePath", "s", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", MockItem::getProp, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_VTABLE_END,
};

int main() {
    SniPixmap pm;
    pm.width = 2;
    pm.height = 2;
    pm.argb.resize(16, 0xff);
    CHECK(pm.valid());

    SniWatcher watcher;
    if (!watcher.start()) {
        std::printf("skip D-Bus tests: SniWatcher::start failed\n");
        return 0;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!watcher.registered() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!watcher.registered()) {
        std::printf("skip D-Bus tests: no session bus available\n");
        watcher.stop();
        return 0;
    }

    sd_bus *appBus = nullptr;
    if (sd_bus_open_user(&appBus) < 0 || !appBus) {
        watcher.stop();
        return 0;
    }
    MockItem mock;
    sd_bus_slot *slot = nullptr;
    sd_bus_add_object_vtable(appBus, &slot, "/org/example/Tray", "org.kde.StatusNotifierItem", kItemVtable, &mock);

    sd_bus_error err = SD_BUS_ERROR_NULL;
    const int r = sd_bus_call_method(appBus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                                     "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                                     &err, nullptr, "s", "/org/example/Tray");
    sd_bus_error_free(&err);
    CHECK(r >= 0);

    std::vector<SniItem> items;
    const auto d2 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < d2) {
        while (sd_bus_process(appBus, nullptr) > 0) {}
        watcher.take(items);
        if (!items.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(items.size() == 1);
    if (!items.empty()) {
        CHECK(items[0].id == "mock-tray");
        CHECK(items[0].title == "Mock Tray");
        CHECK(items[0].iconName == "network-wireless");
        CHECK(items[0].menuPath == "/MenuBar");
        CHECK(items[0].iconPixmap.size() == 1);
        CHECK(items[0].iconPixmap[0].valid());

        watcher.activate(items[0].key, 10, 20);
        watcher.secondaryActivate(items[0].key, 10, 20);
        watcher.scroll(items[0].key, 120, "vertical");
        const auto d3 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((mock.activated == 0 || mock.secondary == 0 || mock.scrolled == 0) &&
               std::chrono::steady_clock::now() < d3) {
            while (sd_bus_process(appBus, nullptr) > 0) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(mock.activated == 1);
        CHECK(mock.secondary == 1);
        CHECK(mock.scrolled == 120);
    }

    sd_bus_slot_unref(slot);
    sd_bus_unref(appBus);

    const auto d4 = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < d4) {
        watcher.take(items);
        if (items.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(items.empty());

    watcher.stop();
    return fails ? 1 : 0;
}
