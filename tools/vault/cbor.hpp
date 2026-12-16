// CBOR (RFC 8949) the way Qt's QCborValue reads and writes it, for the vault's index: what the Qt
// version of myshell-vault wrote opens here, and a page read and written back unchanged comes out
// byte for byte the same (its name stays: pages are named by their bytes' hash).
//
// Writing, as QCborValue::toCbor() with no options: integers in their shortest form, doubles as 64-bit
// floats, definite lengths, map entries in insertion order. Reading takes anything well-formed
// (indefinite lengths, half and single floats, tags, simple values). The accessors are QCborValue's:
// a missing key or another type gives Undefined, 0, "", false or an empty array or map.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vault::cbor {

struct Value {
    enum Type : uint8_t { Undefined, Null, False, True, Integer, Double, Bytes, String, Array, Map, Tag, Simple };
    Type type = Undefined;
    int64_t i = 0;         // Integer; Tag: the tag number; Simple: its value
    double d = 0;          // Double
    std::string s;         // Bytes, String (UTF-8)
    std::vector<Value> a;  // Array; Tag: its one item
    std::vector<std::pair<Value, Value>> m;  // Map, in order

    Value() = default;
    Value(int v) : type(Integer), i(v) {}
    Value(int64_t v) : type(Integer), i(v) {}
    Value(uint32_t v) : type(Integer), i(v) {}
    Value(bool v) : type(v ? True : False) {}
    Value(double v) : type(Double), d(v) {}
    Value(const char *v) : type(String), s(v) {}
    Value(std::string v) : type(String), s(std::move(v)) {}
    static Value bytes(std::string b) {
        Value v;
        v.type = Bytes;
        v.s = std::move(b);
        return v;
    }
    static Value array(std::vector<Value> items = {}) {
        Value v;
        v.type = Array;
        v.a = std::move(items);
        return v;
    }
    static Value map(std::vector<std::pair<Value, Value>> entries = {}) {
        Value v;
        v.type = Map;
        v.m = std::move(entries);
        return v;
    }

    bool isMap() const { return type == Map; }
    bool isArray() const { return type == Array; }
    bool isUndefined() const { return type == Undefined; }

    // QCborValue's conversions
    int64_t toInteger(int64_t def = 0) const;
    std::string toString() const { return type == String ? s : std::string(); }
    std::string toByteArray() const { return type == Bytes ? s : std::string(); }
    bool toBool() const { return type == True; }
    const std::vector<Value> &toArray() const;

    // As a map with text keys (QCborMap): value(), insert() (in place if there, else at the end),
    // take() (out of it; Undefined if not there), contains().
    const Value &value(const std::string &key) const;
    void insert(const std::string &key, Value v);
    Value take(const std::string &key);
    bool contains(const std::string &key) const;
    bool empty() const { return type == Map ? m.empty() : type == Array ? a.empty() : true; }

    bool operator==(const Value &o) const;
};

// The encoding (QCborValue::toCbor).
std::string encode(const Value &v);
// The value; Undefined (and *ok false) for bytes that aren't one CBOR item.
Value decode(const std::string &bytes, bool *ok = nullptr);

}  // namespace vault::cbor
