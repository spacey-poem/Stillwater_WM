#include "services/sdbus.hpp"

namespace stillwater::svc::sdbus {

bool readVar(sd_bus_message *m, Var &v) {
    v = Var{};
    char type = 0;
    const char *contents = nullptr;
    if (sd_bus_message_peek_type(m, &type, &contents) <= 0 || type != 'v' || !contents) return false;
    if (sd_bus_message_enter_container(m, 'v', contents) < 0) return false;
    int r = 0;
    v.type = contents[0];
    switch (contents[0]) {
    case 'b': { int x = 0; r = sd_bus_message_read_basic(m, 'b', &x); v.i = x; break; }
    case 'y': { uint8_t x = 0; r = sd_bus_message_read_basic(m, 'y', &x); v.i = x; break; }
    case 'n': { int16_t x = 0; r = sd_bus_message_read_basic(m, 'n', &x); v.i = x; break; }
    case 'q': { uint16_t x = 0; r = sd_bus_message_read_basic(m, 'q', &x); v.i = x; break; }
    case 'i': { int32_t x = 0; r = sd_bus_message_read_basic(m, 'i', &x); v.i = x; break; }
    case 'u': { uint32_t x = 0; r = sd_bus_message_read_basic(m, 'u', &x); v.i = x; break; }
    case 'x': { int64_t x = 0; r = sd_bus_message_read_basic(m, 'x', &x); v.i = x; break; }
    case 't': { uint64_t x = 0; r = sd_bus_message_read_basic(m, 't', &x); v.i = int64_t(x); break; }
    case 'd': { r = sd_bus_message_read_basic(m, 'd', &v.d); v.i = int64_t(v.d); break; }
    case 's':
    case 'o':
    case 'g': {
        const char *s = nullptr;
        r = sd_bus_message_read_basic(m, contents[0], &s);
        v.s = s ? s : "";
        break;
    }
    case 'a':
        if (!std::strcmp(contents, "as") || !std::strcmp(contents, "ao")) {
            v.type = 'A';
            r = sd_bus_message_enter_container(m, 'a', contents + 1);
            if (r >= 0) {
                const char *s = nullptr;
                while ((r = sd_bus_message_read_basic(m, contents[1], &s)) > 0) v.strs.emplace_back(s ? s : "");
                sd_bus_message_exit_container(m);
            }
        } else if (!std::strcmp(contents, "ay")) {
            v.type = 'Y';
            const void *p = nullptr;
            size_t n = 0;
            r = sd_bus_message_read_array(m, 'y', &p, &n);
            if (r >= 0 && p) v.bytes.assign(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
        } else {
            v.type = 0;
            r = sd_bus_message_skip(m, contents);
        }
        break;
    default:
        v.type = 0;
        r = sd_bus_message_skip(m, contents);
    }
    sd_bus_message_exit_container(m);
    return r >= 0;
}

bool get(sd_bus *bus, const char *dest, const char *path, const char *iface, const char *name, Var &out) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    const int r = sd_bus_call_method(bus, dest, path, "org.freedesktop.DBus.Properties", "Get", &err, &reply, "ss", iface, name);
    sd_bus_error_free(&err);
    if (r < 0) return false;
    const bool ok = readVar(reply, out);
    sd_bus_message_unref(reply);
    return ok;
}

namespace {
int onReply(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *done = static_cast<Reply *>(ud);
    const sd_bus_error *e = sd_bus_message_get_error(m);
    if (*done) (*done)(m, e);
    return 0;
}
void freeReply(void *ud) { delete static_cast<Reply *>(ud); }
}  // namespace

bool callAsync(sd_bus *bus, const char *dest, const char *path, const char *iface, const char *member,
               const std::function<int(sd_bus_message *)> &args, Reply done, uint64_t timeoutUs) {
    sd_bus_message *m = nullptr;
    if (sd_bus_message_new_method_call(bus, &m, dest, path, iface, member) < 0) return false;
    if (args && args(m) < 0) {
        sd_bus_message_unref(m);
        return false;
    }
    auto *ud = new Reply(std::move(done));
    sd_bus_slot *slot = nullptr;
    // 25 s unless told otherwise: a Bluetooth connect can take its time.
    const int r = sd_bus_call_async(bus, &slot, m, onReply, ud, timeoutUs);
    sd_bus_message_unref(m);
    if (r < 0) {
        delete ud;
        return false;
    }
    // The bus owns the slot; the callback's state goes when it does (also
    // when the connection closes before the reply).
    sd_bus_slot_set_destroy_callback(slot, freeReply);
    sd_bus_slot_set_floating(slot, 1);
    sd_bus_slot_unref(slot);
    return true;
}

std::string errorText(const sd_bus_error *e) {
    if (!e || !sd_bus_error_is_set(e)) return "";
    if (e->message && *e->message) return e->message;
    return e->name ? e->name : "failed";
}

}  // namespace stillwater::svc::sdbus
