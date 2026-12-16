// BlueZ: the adapter (power, discovering, discoverable) and devices:
// name, kind (freedesktop icon name), battery, link state, and Agent1
// implementation for PIN, passkey, and confirmation pairing requests.
#include "services/backends.hpp"
#include "services/sdbus.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace stillwater::svc {

namespace {

constexpr const char *kBlueZ = "org.bluez";
constexpr const char *kAgentPath = "/org/myshell/BluetoothAgent";
constexpr const char *kAgentIface = "org.bluez.Agent1";

int onSignal(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *member = sd_bus_message_get_member(msg);
    if (!member) return 0;
    if (!std::strcmp(member, "InterfacesAdded") || !std::strcmp(member, "InterfacesRemoved")) {
        st->dirty |= Bt;
        return 0;
    }
    const char *iface = nullptr;
    if (std::strcmp(member, "PropertiesChanged") || sd_bus_message_read_basic(msg, 's', &iface) < 0 || !iface) return 0;
    // Not RSSI, manufacturer data or the like while something scans.
    static const char *adapter[] = {"Powered", "Discovering", "Discoverable", "Alias", "Name"};
    static const char *device[] = {"Connected", "Paired", "Alias", "Name", "Icon", "Appearance", "Class", "UUIDs"};
    sdbus::forEachEntry(msg, [&](const char *name, sd_bus_message *m) {
        sd_bus_message_skip(m, "v");
        if (!std::strcmp(iface, "org.bluez.Adapter1")) {
            for (const char *a : adapter) if (!std::strcmp(name, a)) st->dirty |= Bt;
        } else if (!std::strcmp(iface, "org.bluez.Device1")) {
            for (const char *d : device) if (!std::strcmp(name, d)) st->dirty |= Bt;
        } else if (!std::strcmp(iface, "org.bluez.Battery1") && !std::strcmp(name, "Percentage")) {
            st->dirty |= Bt;
        }
    });
    return 0;
}

bool isAddressString(const std::string &s) {
    if (s.size() == 17) {
        const char sep = s[2];
        if (sep == ':' || sep == '-' || sep == '_') {
            for (size_t k = 0; k < 17; ++k) {
                if (k % 3 == 2) {
                    if (s[k] != sep) return false;
                } else if (!std::isxdigit(static_cast<unsigned char>(s[k]))) {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

std::string rule(const char *iface) {
    return std::string("type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='") +
           iface + "'";
}

std::string deviceName(BusState &st, const std::string &path) {
    for (const auto &d : st.status.bluetooth.devices) {
        if (d.path == path && !d.name.empty() && !isAddressString(d.name)) return d.name;
    }
    sdbus::Var v;
    if (sdbus::get(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Name", v) && !v.s.empty() && !isAddressString(v.s)) return v.s;
    if (sdbus::get(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Alias", v) && !v.s.empty() && !isAddressString(v.s)) return v.s;
    if (sdbus::get(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Address", v) && !v.s.empty()) return v.s;
    return "Bluetooth device";
}

void clearPendingAgent(BusState &st, bool notifyError = true) {
    if (st.btAgentMsg) {
        if (notifyError) {
            sd_bus_reply_method_errorf(st.btAgentMsg, "org.bluez.Error.Canceled", "Prompt superseded");
        }
        sd_bus_message_unref(st.btAgentMsg);
        st.btAgentMsg = nullptr;
    }
    st.status.bluetooth.pairingRequest = {};
}

int onAgentRelease(sd_bus_message *, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    clearPendingAgent(*st, false);
    st->dirty |= Bt;
    return 1;
}

int onAgentCancel(sd_bus_message *, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    clearPendingAgent(*st, false);
    st->dirty |= Bt;
    return 1;
}

int onAgentRequestPinCode(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    clearPendingAgent(*st);
    st->btAgentMsg = sd_bus_message_ref(m);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "pin",
        .code = "",
        .active = true,
    };
    st->dirty |= Bt;
    return 1;
}

int onAgentDisplayPinCode(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr, *pin = nullptr;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    if (sd_bus_message_read_basic(m, 's', &pin) < 0 || !pin) return -EINVAL;
    clearPendingAgent(*st);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "display",
        .code = pin,
        .active = true,
    };
    st->dirty |= Bt;
    return sd_bus_reply_method_return(m, "");
}

int onAgentRequestPasskey(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    clearPendingAgent(*st);
    st->btAgentMsg = sd_bus_message_ref(m);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "passkey",
        .code = "",
        .active = true,
    };
    st->dirty |= Bt;
    return 1;
}

int onAgentDisplayPasskey(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr;
    uint32_t passkey = 0;
    uint16_t entered = 0;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    if (sd_bus_message_read_basic(m, 'u', &passkey) < 0) return -EINVAL;
    if (sd_bus_message_read_basic(m, 'q', &entered) < 0) return -EINVAL;
    if (entered > 0) return 1;
    clearPendingAgent(*st);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%06u", passkey);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "display",
        .code = buf,
        .active = true,
    };
    st->dirty |= Bt;
    return sd_bus_reply_method_return(m, "");
}

int onAgentRequestConfirmation(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr;
    uint32_t passkey = 0;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    if (sd_bus_message_read_basic(m, 'u', &passkey) < 0) return -EINVAL;
    clearPendingAgent(*st);
    st->btAgentMsg = sd_bus_message_ref(m);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%06u", passkey);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "confirm",
        .code = buf,
        .active = true,
    };
    st->dirty |= Bt;
    return 1;
}

int onAgentRequestAuthorization(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    clearPendingAgent(*st);
    st->btAgentMsg = sd_bus_message_ref(m);
    st->status.bluetooth.pairingRequest = {
        .path = dev,
        .name = deviceName(*st, dev),
        .kind = "authorize",
        .code = "",
        .active = true,
    };
    st->dirty |= Bt;
    return 1;
}

int onAgentAuthorizeService(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *dev = nullptr, *uuid = nullptr;
    if (sd_bus_message_read_basic(m, 'o', &dev) < 0 || !dev) return -EINVAL;
    if (sd_bus_message_read_basic(m, 's', &uuid) < 0) return -EINVAL;
    bool isPaired = false;
    for (const auto &d : st->status.bluetooth.devices) {
        if (d.path == dev && d.paired) { isPaired = true; break; }
    }
    if (isPaired) {
        return sd_bus_reply_method_return(m, "");
    }
    return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Device is not paired");
}

static const sd_bus_vtable kAgentVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release", "", "", onAgentRelease, 0),
    SD_BUS_METHOD("RequestPinCode", "o", "s", onAgentRequestPinCode, 0),
    SD_BUS_METHOD("DisplayPinCode", "os", "", onAgentDisplayPinCode, 0),
    SD_BUS_METHOD("RequestPasskey", "o", "u", onAgentRequestPasskey, 0),
    SD_BUS_METHOD("DisplayPasskey", "ouq", "", onAgentDisplayPasskey, 0),
    SD_BUS_METHOD("RequestConfirmation", "ou", "", onAgentRequestConfirmation, 0),
    SD_BUS_METHOD("RequestAuthorization", "o", "", onAgentRequestAuthorization, 0),
    SD_BUS_METHOD("AuthorizeService", "os", "", onAgentAuthorizeService, 0),
    SD_BUS_METHOD("Cancel", "", "", onAgentCancel, 0),
    SD_BUS_VTABLE_END
};

void registerBluetoothAgent(BusState &st) {
    if (!st.sys) return;
    if (!st.btAgentSlot) {
        if (sd_bus_add_object_vtable(st.sys, &st.btAgentSlot, kAgentPath, kAgentIface, kAgentVtable, &st) < 0) {
            return;
        }
    }
    sdbus::callAsync(st.sys, kBlueZ, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                     [](sd_bus_message *m) {
                         return sd_bus_message_append(m, "os", kAgentPath, "KeyboardDisplay");
                     },
                     [&st](sd_bus_message *, const sd_bus_error *e) {
                         if (!e || (e->name && !std::strcmp(e->name, "org.bluez.Error.AlreadyExists"))) {
                             sdbus::callAsync(st.sys, kBlueZ, "/org/bluez", "org.bluez.AgentManager1",
                                              "RequestDefaultAgent",
                                              [](sd_bus_message *m) {
                                                  return sd_bus_message_append(m, "o", kAgentPath);
                                              }, nullptr);
                         }
                     });
}

}  // namespace

void bluetoothMatches(BusState &st) {
    for (const char *iface : {"org.bluez.Adapter1", "org.bluez.Device1", "org.bluez.Battery1"})
        sd_bus_add_match(st.sys, nullptr, rule(iface).c_str(), onSignal, &st);
    sd_bus_add_match(st.sys, nullptr, "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager'", onSignal, &st);
    registerBluetoothAgent(st);
}

// GetManagedObjects: a{oa{sa{sv}}}.
void readBluetooth(BusState &st) {
    Bluetooth b;
    b.pairingRequest = st.status.bluetooth.pairingRequest;
    st.adapter.clear();
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    const int r = sd_bus_call_method(st.sys, kBlueZ, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", &err, &reply, "");
    sd_bus_error_free(&err);
    if (r < 0) {
        st.status.bluetooth = b;
        return;
    }
    registerBluetoothAgent(st);
    const uint64_t now = monoMs();
    if (sd_bus_message_enter_container(reply, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(reply, 'e', "oa{sa{sv}}") > 0) {
            const char *path = nullptr;
            sd_bus_message_read_basic(reply, 'o', &path);
            BtDevice d;
            d.path = path ? path : "";
            bool isDevice = false;
            std::string rawName, rawAlias;
            bool isFastPair = false;
            sd_bus_message_enter_container(reply, 'a', "{sa{sv}}");
            while (sd_bus_message_enter_container(reply, 'e', "sa{sv}") > 0) {
                const char *iface = nullptr;
                sd_bus_message_read_basic(reply, 's', &iface);
                const std::string i = iface ? iface : "";
                const bool adapter = i == "org.bluez.Adapter1";
                if (adapter && st.adapter.empty()) {
                    st.adapter = d.path;
                    b.available = true;
                }
                if (i == "org.bluez.Device1") isDevice = true;
                sdbus::readDict(reply, [&](const char *name, const sdbus::Var &v) {
                    if (adapter && st.adapter == d.path) {
                        if (!std::strcmp(name, "Powered")) b.powered = v.b();
                        else if (!std::strcmp(name, "Discovering")) b.discovering = v.b();
                        else if (!std::strcmp(name, "Discoverable")) b.discoverable = v.b();
                        else if (!std::strcmp(name, "Alias")) b.adapterName = v.s;
                        else if (!std::strcmp(name, "Name") && b.adapterName.empty()) b.adapterName = v.s;
                    } else if (i == "org.bluez.Device1") {
                        if (!std::strcmp(name, "Address")) d.address = v.s;
                        else if (!std::strcmp(name, "Alias")) rawAlias = v.s;
                        else if (!std::strcmp(name, "Name")) rawName = v.s;
                        else if (!std::strcmp(name, "Icon")) d.icon = v.s;
                        else if (!std::strcmp(name, "Appearance") && d.icon.empty()) {
                            if (v.i == 961) d.icon = "input-keyboard";
                            else if (v.i == 962) d.icon = "input-mouse";
                            else if (v.i == 963 || v.i == 964) d.icon = "input-gaming";
                        } else if (!std::strcmp(name, "Class") && d.icon.empty()) {
                            const uint32_t c = uint32_t(v.i);
                            const uint32_t major = (c >> 8) & 0x1f;
                            if (major == 1) d.icon = "computer";
                            else if (major == 2) d.icon = "phone";
                            else if (major == 4) d.icon = "audio-headset";
                            else if (major == 5) {
                                if (c & 0x40) d.icon = "input-keyboard";
                                else if (c & 0x80) d.icon = "input-mouse";
                                else d.icon = "input-gaming";
                            } else if (major == 7) d.icon = "watch";
                        } else if (!std::strcmp(name, "UUIDs")) {
                            for (const auto &u : v.strs) {
                                if (u.find("fcf1") != std::string::npos) isFastPair = true;
                            }
                        } else if (!std::strcmp(name, "Paired")) d.paired = v.b();
                        else if (!std::strcmp(name, "Connected")) d.connected = v.b();
                    } else if (i == "org.bluez.Battery1" && !std::strcmp(name, "Percentage")) {
                        d.battery = int(v.i);
                    }
                });
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
            sd_bus_message_exit_container(reply);
            if (!isDevice) continue;

            const bool hasRealRawName = !rawName.empty() && !isAddressString(rawName);
            // Ignore nameless Fast Pair background beacons (e.g. from nearby Android phones not in pairing mode)
            if (!d.paired && !hasRealRawName && isFastPair) continue;

            if (!rawAlias.empty() && !isAddressString(rawAlias) && rawAlias != rawName && !rawName.empty()) {
                d.name = rawAlias;
            } else if (!rawName.empty() && !isAddressString(rawName)) {
                d.name = rawName;
            } else if (!rawAlias.empty() && !isAddressString(rawAlias)) {
                d.name = rawAlias;
            } else if (!rawName.empty()) {
                d.name = rawName;
            } else if (!rawAlias.empty()) {
                d.name = rawAlias;
            } else {
                d.name = d.address;
            }
            if (d.name.empty() && d.address.empty()) continue;
            if (auto p = st.btPending.find(d.path); p != st.btPending.end()) d.state = p->second;
            if (auto e = st.btErrors.find(d.path); e != st.btErrors.end() && now < e->second.second) d.error = e->second.first;
            if (d.connected) ++b.connected;
            b.devices.push_back(d);
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    // Connected first, then paired, then by name.
    std::sort(b.devices.begin(), b.devices.end(), [](const BtDevice &x, const BtDevice &y) {
        if (x.connected != y.connected) return x.connected;
        if (x.paired != y.paired) return x.paired;
        return x.name < y.name;
    });
    st.status.bluetooth = b;
}

void bluetoothCommand(BusState &st, const Command &c) {
    if (st.adapter.empty()) readBluetooth(st);
    if (c.kind == Command::BtPower) {
        if (st.adapter.empty()) return;
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_set_property(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "Powered", &err, "b", int(c.on));
        sd_bus_error_free(&err);
        if (!c.on) {
            st.btScanning = false;
            st.btScanUntil = 0;
            sd_bus_error derr = SD_BUS_ERROR_NULL;
            sd_bus_set_property(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "Discoverable", &derr, "b", 0);
            sd_bus_error_free(&derr);
        }
        return;
    }
    if (c.kind == Command::BtPair) {
        const std::string path = c.target;
        if (path.empty()) return;
        st.btPending[path] = "pairing";
        st.btErrors.erase(path);
        st.dirty |= Bt;
        // Pause inquiry while pairing for reliable auth exchange
        if (st.status.bluetooth.discovering && !st.adapter.empty()) {
            sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "StopDiscovery", nullptr, nullptr);
        }
        sdbus::callAsync(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Pair", nullptr,
                         [&st, path](sd_bus_message *, const sd_bus_error *e) {
                             st.btPending.erase(path);
                             if (e) {
                                 st.btErrors[path] = {sdbus::errorText(e), monoMs() + 8000};
                             } else {
                                 // Set Trusted so device can reconnect automatically later
                                 sd_bus_error terr = SD_BUS_ERROR_NULL;
                                 sd_bus_set_property(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Trusted", &terr, "b", 1);
                                 sd_bus_error_free(&terr);
                                 st.btPending[path] = "connecting";
                                 sdbus::callAsync(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "Connect", nullptr,
                                                  [&st, path](sd_bus_message *, const sd_bus_error *ce) {
                                                      st.btPending.erase(path);
                                                      if (ce) st.btErrors[path] = {sdbus::errorText(ce), monoMs() + 8000};
                                                      st.dirty |= Bt;
                                                  });
                             }
                             if (st.btScanning && !st.status.bluetooth.discovering && !st.adapter.empty()) {
                                 sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "StartDiscovery", nullptr, nullptr);
                             }
                             st.dirty |= Bt;
                         });
        return;
    }
    if (c.kind == Command::BtPairAccept) {
        if (st.btAgentMsg) {
            const std::string kind = st.status.bluetooth.pairingRequest.kind;
            if (kind == "pin") {
                sd_bus_reply_method_return(st.btAgentMsg, "s", c.text.c_str());
            } else if (kind == "passkey") {
                uint32_t pk = 0;
                try { pk = static_cast<uint32_t>(std::stoul(c.text)); } catch (...) {}
                sd_bus_reply_method_return(st.btAgentMsg, "u", pk);
            } else {
                sd_bus_reply_method_return(st.btAgentMsg, "");
            }
            sd_bus_message_unref(st.btAgentMsg);
            st.btAgentMsg = nullptr;
        }
        st.status.bluetooth.pairingRequest = {};
        st.dirty |= Bt;
        return;
    }
    if (c.kind == Command::BtPairReject) {
        const std::string path = !c.target.empty() ? c.target : st.status.bluetooth.pairingRequest.path;
        if (!path.empty()) {
            st.btPending.erase(path);
            sdbus::callAsync(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", "CancelPairing", nullptr, nullptr);
        }
        if (st.btAgentMsg) {
            sd_bus_reply_method_errorf(st.btAgentMsg, "org.bluez.Error.Rejected", "Pairing rejected by user");
            sd_bus_message_unref(st.btAgentMsg);
            st.btAgentMsg = nullptr;
        }
        st.status.bluetooth.pairingRequest = {};
        if (st.btScanning && !st.status.bluetooth.discovering && !st.adapter.empty()) {
            sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "StartDiscovery", nullptr, nullptr);
        }
        st.dirty |= Bt;
        return;
    }
    if (c.kind == Command::BtForget) {
        const std::string path = c.target;
        if (path.empty() || st.adapter.empty()) return;
        sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "RemoveDevice",
                         [path](sd_bus_message *m) {
                             return sd_bus_message_append(m, "o", path.c_str());
                         },
                         [&st](sd_bus_message *, const sd_bus_error *) {
                             st.dirty |= Bt;
                         });
        return;
    }
    if (c.kind == Command::BtScan) {
        if (st.adapter.empty()) return;
        st.btScanning = c.on;
        if (c.on) {
            st.btScanUntil = monoMs() + 15000;
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_set_property(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "DiscoverableTimeout", &err, "u", 0);
            sd_bus_error_free(&err);
            sd_bus_set_property(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "Discoverable", &err, "b", 1);
            sd_bus_error_free(&err);
            if (!st.status.bluetooth.discovering) {
                sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1",
                                 "StartDiscovery", nullptr,
                                 [&st](sd_bus_message *, const sd_bus_error *e) {
                                     if (!e || (e->name && !std::strcmp(e->name, "org.bluez.Error.InProgress"))) {
                                         st.status.bluetooth.discovering = true;
                                     }
                                     st.dirty |= Bt;
                                 });
            }
        } else {
            st.btScanUntil = 0;
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_set_property(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1", "Discoverable", &err, "b", 0);
            sd_bus_error_free(&err);
            if (st.status.bluetooth.discovering) {
                sdbus::callAsync(st.sys, kBlueZ, st.adapter.c_str(), "org.bluez.Adapter1",
                                 "StopDiscovery", nullptr,
                                 [&st](sd_bus_message *, const sd_bus_error *) {
                                     st.dirty |= Bt;
                                 });
            }
        }
        st.dirty |= Bt;
        return;
    }
    if (c.kind != Command::BtConnect && c.kind != Command::BtDisconnect) return;
    const std::string path = c.target;
    if (path.empty()) return;
    const bool connect = c.kind == Command::BtConnect;
    st.btPending[path] = connect ? "connecting" : "disconnecting";
    st.btErrors.erase(path);
    st.dirty |= Bt;
    sdbus::callAsync(st.sys, kBlueZ, path.c_str(), "org.bluez.Device1", connect ? "Connect" : "Disconnect", nullptr,
                     [&st, path](sd_bus_message *, const sd_bus_error *e) {
                         st.btPending.erase(path);
                         if (e) st.btErrors[path] = {sdbus::errorText(e), monoMs() + 8000};
                         st.dirty |= Bt;
                     });
}

}  // namespace stillwater::svc
