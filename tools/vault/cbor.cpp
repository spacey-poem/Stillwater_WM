#include "cbor.hpp"

#include <cmath>
#include <cstring>
#include <limits>

namespace vault::cbor {

namespace {

const Value kUndefined;
const std::vector<Value> kNoItems;

void head(std::string &out, int major, uint64_t n) {
    const uint8_t mt = uint8_t(major << 5);
    if (n < 24) {
        out += char(mt | n);
    } else if (n <= 0xff) {
        out += char(mt | 24);
        out += char(n);
    } else if (n <= 0xffff) {
        out += char(mt | 25);
        for (int s = 8; s >= 0; s -= 8) out += char(n >> s);
    } else if (n <= 0xffffffffULL) {
        out += char(mt | 26);
        for (int s = 24; s >= 0; s -= 8) out += char(n >> s);
    } else {
        out += char(mt | 27);
        for (int s = 56; s >= 0; s -= 8) out += char(n >> s);
    }
}

void enc(std::string &out, const Value &v) {
    switch (v.type) {
    case Value::Undefined: out += char(0xf7); break;
    case Value::Null: out += char(0xf6); break;
    case Value::False: out += char(0xf4); break;
    case Value::True: out += char(0xf5); break;
    case Value::Integer:
        if (v.i >= 0) head(out, 0, uint64_t(v.i));
        else head(out, 1, uint64_t(-1 - v.i));
        break;
    case Value::Double: {
        uint64_t bits;
        std::memcpy(&bits, &v.d, 8);
        out += char(0xfb);
        for (int s = 56; s >= 0; s -= 8) out += char(bits >> s);
        break;
    }
    case Value::Bytes: head(out, 2, v.s.size()); out += v.s; break;
    case Value::String: head(out, 3, v.s.size()); out += v.s; break;
    case Value::Array:
        head(out, 4, v.a.size());
        for (const Value &x : v.a) enc(out, x);
        break;
    case Value::Map:
        head(out, 5, v.m.size());
        for (const auto &[k, x] : v.m) {
            enc(out, k);
            enc(out, x);
        }
        break;
    case Value::Tag:
        head(out, 6, uint64_t(v.i));
        enc(out, v.a.empty() ? kUndefined : v.a[0]);
        break;
    case Value::Simple:
        if (v.i < 24) out += char(0xe0 | v.i);
        else {
            out += char(0xf8);
            out += char(v.i);
        }
        break;
    }
}

struct Reader {
    const uint8_t *p, *end;
    int depth = 0;
    bool ok = true;

    bool need(size_t n) {
        if (size_t(end - p) < n) ok = false;
        return ok;
    }
    uint64_t arg(uint8_t ai, bool *indefinite) {
        *indefinite = false;
        if (ai < 24) return ai;
        int len = ai == 24 ? 1 : ai == 25 ? 2 : ai == 26 ? 4 : ai == 27 ? 8 : 0;
        if (ai == 31) {
            *indefinite = true;
            return 0;
        }
        if (!len || !need(size_t(len))) {
            ok = false;
            return 0;
        }
        uint64_t n = 0;
        for (int k = 0; k < len; ++k) n = (n << 8) | *p++;
        return n;
    }
    // A string's bytes, definite or in chunks.
    bool chunks(int major, uint64_t n, bool indefinite, std::string *out) {
        if (!indefinite) {
            if (!need(n)) return false;
            out->append(reinterpret_cast<const char *>(p), size_t(n));
            p += n;
            return true;
        }
        for (;;) {
            if (!need(1)) return false;
            if (*p == 0xff) {
                ++p;
                return true;
            }
            const uint8_t b = *p++;
            if ((b >> 5) != major) return ok = false;
            bool ind;
            const uint64_t len = arg(b & 31, &ind);
            if (!ok || ind || !need(len)) return ok = false;
            out->append(reinterpret_cast<const char *>(p), size_t(len));
            p += len;
        }
    }
    static double half(uint16_t h) {
        const int e = (h >> 10) & 0x1f, m = h & 0x3ff;
        double v = e == 0 ? std::ldexp(m, -24) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp(m + 1024, e - 25);
        return (h & 0x8000) ? -v : v;
    }
    bool atBreak() {
        if (!need(1)) return false;
        if (*p == 0xff) {
            ++p;
            return true;
        }
        return false;
    }
    Value item() {
        Value v;
        if (!need(1) || ++depth > 512) {
            ok = false;
            return v;
        }
        const uint8_t b = *p++;
        const int major = b >> 5, ai = b & 31;
        bool indefinite = false;
        if (major == 7) {
            if (ai == 20) v.type = Value::False;
            else if (ai == 21) v.type = Value::True;
            else if (ai == 22) v.type = Value::Null;
            else if (ai == 23) v.type = Value::Undefined;
            else if (ai == 24) {
                if (need(1)) {
                    v.type = Value::Simple;
                    v.i = *p++;
                }
            } else if (ai == 25 || ai == 26 || ai == 27) {
                const int len = ai == 25 ? 2 : ai == 26 ? 4 : 8;
                if (need(size_t(len))) {
                    uint64_t n = 0;
                    for (int k = 0; k < len; ++k) n = (n << 8) | *p++;
                    v.type = Value::Double;
                    if (len == 2) v.d = half(uint16_t(n));
                    else if (len == 4) {
                        float f;
                        const uint32_t bits = uint32_t(n);
                        std::memcpy(&f, &bits, 4);
                        v.d = f;
                    } else std::memcpy(&v.d, &n, 8);
                }
            } else if (ai < 20) {
                v.type = Value::Simple;
                v.i = ai;
            } else {
                ok = false;
            }
            --depth;
            return v;
        }
        const uint64_t n = arg(uint8_t(ai), &indefinite);
        if (!ok) return v;
        switch (major) {
        case 0:
            if (n > uint64_t(std::numeric_limits<int64_t>::max())) {
                v.type = Value::Double;
                v.d = double(n);
            } else {
                v.type = Value::Integer;
                v.i = int64_t(n);
            }
            break;
        case 1:
            if (n > uint64_t(std::numeric_limits<int64_t>::max())) {
                v.type = Value::Double;
                v.d = -1.0 - double(n);
            } else {
                v.type = Value::Integer;
                v.i = -1 - int64_t(n);
            }
            break;
        case 2:
        case 3:
            v.type = major == 2 ? Value::Bytes : Value::String;
            chunks(major, n, indefinite, &v.s);
            break;
        case 4:
            v.type = Value::Array;
            if (indefinite) {
                while (ok && !atBreak() && ok) v.a.push_back(item());
            } else {
                if (n > size_t(end - p)) ok = false;  // each item is at least a byte
                for (uint64_t k = 0; ok && k < n; ++k) v.a.push_back(item());
            }
            break;
        case 5:
            v.type = Value::Map;
            if (indefinite) {
                while (ok && !atBreak() && ok) {
                    Value key = item();
                    Value val = item();
                    v.m.emplace_back(std::move(key), std::move(val));
                }
            } else {
                if (n > size_t(end - p) / 2) ok = false;
                for (uint64_t k = 0; ok && k < n; ++k) {
                    Value key = item();
                    Value val = item();
                    v.m.emplace_back(std::move(key), std::move(val));
                }
            }
            break;
        case 6:
            v.type = Value::Tag;
            v.i = int64_t(n);
            v.a.push_back(item());
            break;
        }
        --depth;
        return v;
    }
};

}  // namespace

int64_t Value::toInteger(int64_t def) const {
    if (type == Integer) return i;
    if (type == Double) {
        if (std::isnan(d)) return 0;
        if (d >= 9.2233720368547758e18) return std::numeric_limits<int64_t>::max();
        if (d <= -9.2233720368547758e18) return std::numeric_limits<int64_t>::min();
        return int64_t(d);
    }
    return def;
}

const std::vector<Value> &Value::toArray() const { return type == Array ? a : kNoItems; }

const Value &Value::value(const std::string &key) const {
    if (type != Map) return kUndefined;
    for (const auto &[k, v] : m)
        if (k.type == String && k.s == key) return v;
    return kUndefined;
}

void Value::insert(const std::string &key, Value v) {
    if (type != Map) {
        *this = map();
    }
    for (auto &[k, x] : m)
        if (k.type == String && k.s == key) {
            x = std::move(v);
            return;
        }
    m.emplace_back(Value(key), std::move(v));
}

Value Value::take(const std::string &key) {
    if (type != Map) return {};
    for (auto it = m.begin(); it != m.end(); ++it)
        if (it->first.type == String && it->first.s == key) {
            Value v = std::move(it->second);
            m.erase(it);
            return v;
        }
    return {};
}

bool Value::contains(const std::string &key) const {
    if (type != Map) return false;
    for (const auto &kv : m)
        if (kv.first.type == String && kv.first.s == key) return true;
    return false;
}

bool Value::operator==(const Value &o) const {
    if (type != o.type) return false;
    switch (type) {
    case Integer:
    case Simple: return i == o.i;
    case Double: return d == o.d || (std::isnan(d) && std::isnan(o.d));
    case Bytes:
    case String: return s == o.s;
    case Array: return a == o.a;
    case Map: return m == o.m;
    case Tag: return i == o.i && a == o.a;
    default: return true;
    }
}

std::string encode(const Value &v) {
    std::string out;
    enc(out, v);
    return out;
}

Value decode(const std::string &bytes, bool *ok) {
    Reader r{reinterpret_cast<const uint8_t *>(bytes.data()), reinterpret_cast<const uint8_t *>(bytes.data()) + bytes.size()};
    Value v = r.item();
    if (ok) *ok = r.ok;
    return r.ok ? v : Value();
}

}  // namespace vault::cbor
