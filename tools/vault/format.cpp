#include "format.hpp"

#include "crypto.hpp"

#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <unordered_set>

namespace vault {

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// UTF-8 bytes sort as code points; UTF-16 code units differ from that only where a character past
// U+FFFF (a surrogate pair, 0xD800-0xDBFF first) meets one in U+E000-U+FFFF.
bool Utf16Less::operator()(const std::string &a, const std::string &b) const {
    const size_t n = std::min(a.size(), b.size());
    size_t i = 0;
    while (i < n && a[i] == b[i]) ++i;
    if (i == n) return a.size() < b.size();
    size_t j = i;
    while (j > 0 && (uint8_t(a[j]) & 0xC0) == 0x80) --j;
    const uint8_t la = uint8_t(a[j]), lb = uint8_t(b[j]);
    const bool aAstral = la >= 0xF0, bAstral = lb >= 0xF0;
    const bool aHigh = la == 0xEE || la == 0xEF, bHigh = lb == 0xEE || lb == 0xEF;
    if (aAstral && bHigh) return true;
    if (bAstral && aHigh) return false;
    return uint8_t(a[i]) < uint8_t(b[i]);
}

std::string qCompress(const std::string &plain, int level) {
    uLongf len = compressBound(uLong(plain.size()));
    std::string out(4 + len, '\0');
    const uint32_t n = uint32_t(plain.size());
    out[0] = char(n >> 24), out[1] = char(n >> 16), out[2] = char(n >> 8), out[3] = char(n);
    if (compress2(reinterpret_cast<Bytef *>(out.data() + 4), &len, reinterpret_cast<const Bytef *>(plain.data()),
                  uLong(plain.size()), level) != Z_OK)
        return {};
    out.resize(4 + len);
    return out;
}

std::string qUncompress(const std::string &z) {
    if (z.size() < 4) return {};
    const uint32_t expected = (uint32_t(uint8_t(z[0])) << 24) | (uint32_t(uint8_t(z[1])) << 16) |
                              (uint32_t(uint8_t(z[2])) << 8) | uint32_t(uint8_t(z[3]));
    size_t cap = std::max<size_t>(expected, 1);
    for (;;) {
        if (cap > (size_t(1) << 31)) return {};
        std::string out(cap, '\0');
        uLongf len = uLongf(cap);
        const int r = uncompress(reinterpret_cast<Bytef *>(out.data()), &len, reinterpret_cast<const Bytef *>(z.data() + 4),
                                 uLong(z.size() - 4));
        if (r == Z_OK) {
            out.resize(len);
            return out;
        }
        if (r != Z_BUF_ERROR) return {};
        cap *= 2;
    }
}

std::string toHex(const std::string &bytes) {
    static const char d[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

std::string fromHex(const std::string &hex) {
    auto val = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    // As QByteArray::fromHex: pairs of digits, anything else skipped.
    int hi = -1;
    for (char c : hex) {
        const int v = val(c);
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else {
            out += char(hi << 4 | v);
            hi = -1;
        }
    }
    return out;
}

// ── Thumbnails ──

namespace thumb {

std::string Story::layoutString() const {
    std::string out = std::to_string(cols) + ',' + std::to_string(rows) + ',' + std::to_string(frameW) + ',' +
                      std::to_string(frameH) + ';';
    for (size_t i = 0; i < timesMs.size(); ++i) {
        if (i) out += ',';
        out += std::to_string(timesMs[i]);
    }
    return out;
}

cbor::Value Record::toCbor(bool withBytes) const {
    cbor::Value m = cbor::Value::map();
    m.insert("v", kVersion);
    m.insert("k", int(kind));
    if (srcW > 0) m.insert("w", srcW);
    if (srcH > 0) m.insert("h", srcH);
    if (durationMs > 0) m.insert("d", durationMs);
    if (pages > 0) m.insert("pg", pages);
    if (!hash.empty()) m.insert("th", cbor::Value::bytes(hash));
    if (posterW > 0) {
        m.insert("pw", posterW);
        m.insert("ph", posterH);
    }
    if (withBytes && !poster.empty()) m.insert("p", cbor::Value::bytes(poster));
    if (story.valid()) {
        cbor::Value times = cbor::Value::array();
        for (int64_t t : story.timesMs) times.a.emplace_back(t);
        cbor::Value s = cbor::Value::map({{"c", story.cols}, {"r", story.rows}, {"fw", story.frameW},
                                          {"fh", story.frameH}, {"t", times}});
        if (withBytes && !story.image.empty()) s.insert("i", cbor::Value::bytes(story.image));
        m.insert("s", s);
    }
    return m;
}

Record Record::fromCbor(const cbor::Value &m) {
    Record r;
    if (m.value("v").toInteger() != kVersion) return r;
    r.kind = Kind(m.value("k").toInteger());
    r.srcW = int(m.value("w").toInteger());
    r.srcH = int(m.value("h").toInteger());
    r.durationMs = m.value("d").toInteger();
    r.pages = int(m.value("pg").toInteger());
    r.hash = m.value("th").toByteArray();
    r.posterW = int(m.value("pw").toInteger());
    r.posterH = int(m.value("ph").toInteger());
    r.poster = m.value("p").toByteArray();
    const cbor::Value &s = m.value("s");
    if (s.isMap() && !s.m.empty()) {
        r.story.cols = int(s.value("c").toInteger());
        r.story.rows = int(s.value("r").toInteger());
        r.story.frameW = int(s.value("fw").toInteger());
        r.story.frameH = int(s.value("fh").toInteger());
        for (const cbor::Value &t : s.value("t").toArray()) r.story.timesMs.push_back(t.toInteger());
        r.story.image = s.value("i").toByteArray();
    }
    return r;
}

}  // namespace thumb

namespace format {

namespace {

const char kHeaderMagic[] = "MSV2";
const char kPageMagic[] = "MSP2";
const char kPackMagic[] = "MST2";
constexpr int kMagicSize = 4;
constexpr uint8_t kHeaderVersion = 1;
constexpr uint8_t kKdfArgon2id = 1;
// The header's fields before the wrapped key's nonce: what that key's sealing is bound to.
constexpr int kHeaderBoundSize = 4 + 1 + 1 + 4 + 4 + 4 + kSaltSize;

// Page boundaries: an entry ends its page when its name's hash says so (about one in kPageSpread)
// once the page has kMinPage entries, and always at kMaxPage.
constexpr size_t kMinPage = 256;
constexpr uint32_t kPageSpread = 2048;
constexpr size_t kMaxPage = 4096;
// Tombstones are kept this long: a device away for longer than that may bring a deleted file back.
constexpr int64_t kTombstoneMs = 30LL * 24 * 3600 * 1000;

uint32_t fnv1a(const std::string &s) {
    uint32_t h = 2166136261u;
    for (char c : s) {
        h ^= uint8_t(c);
        h *= 16777619u;
    }
    return h;
}

std::string seal(const std::string &key, const std::string &nonce, const std::string &aad, const std::string &plain) {
    std::string out;
    return crypto::gcm(true, key, nonce, aad, plain, &out) ? out : std::string();
}

bool open(const std::string &key, const std::string &nonce, const std::string &aad, const std::string &sealed,
          std::string *plain) {
    return crypto::gcm(false, key, nonce, aad, sealed, plain);
}

void putU32(std::string &b, uint32_t v) {
    b += char(v >> 24);
    b += char(v >> 16);
    b += char(v >> 8);
    b += char(v);
}

uint32_t getU32(const std::string &b, size_t at) {
    return (uint32_t(uint8_t(b[at])) << 24) | (uint32_t(uint8_t(b[at + 1])) << 16) | (uint32_t(uint8_t(b[at + 2])) << 8) |
           uint32_t(uint8_t(b[at + 3]));
}

std::string headerFor(const std::string &vaultKey, const std::string &password, const KdfParams &p) {
    const std::string salt = crypto::randomBytes(kSaltSize);
    std::string kek = crypto::argon2id(password, salt, p.iterations, p.memKiB, p.lanes);
    if (kek.empty()) return {};
    std::string h(kHeaderMagic, kMagicSize);
    h += char(kHeaderVersion);
    h += char(kKdfArgon2id);
    putU32(h, p.memKiB);
    putU32(h, p.iterations);
    putU32(h, p.lanes);
    h += salt;
    const std::string nonce = crypto::randomBytes(kNonceSize);
    const std::string wrapped = seal(kek, nonce, h, vaultKey);
    crypto::wipe(kek);
    if (wrapped.empty()) return {};
    h += nonce;
    h += wrapped;
    return h;
}

std::string packAad(const std::string &name) { return std::string(kPackMagic, kMagicSize) + name; }

std::string packNonce(const std::string &prefix, uint32_t offset) {
    std::string n = prefix;
    putU32(n, offset);
    return n;
}

// ── Entries <-> CBOR ──

std::string hexPart(const std::string &physicalName) {
    // "file_<32 hex>" -> its 16 bytes.
    const size_t us = physicalName.find('_');
    return fromHex(us == std::string::npos ? physicalName : physicalName.substr(us + 1));
}

cbor::Value refToCbor(const ThumbRef &r, std::vector<std::string> &packs) {
    auto it = std::find(packs.begin(), packs.end(), r.pack);
    int at = int(it - packs.begin());
    if (it == packs.end()) packs.push_back(r.pack);
    return cbor::Value::array({at, int64_t(r.offset), int64_t(r.length)});
}

ThumbRef refFromCbor(const cbor::Value &v, const std::vector<std::string> &packs) {
    const auto &a = v.toArray();
    ThumbRef r;
    if (a.size() != 3) return r;
    const int64_t at = a[0].toInteger();
    if (at >= 0 && size_t(at) < packs.size()) r.pack = packs[size_t(at)];
    r.offset = uint32_t(a[1].toInteger());
    r.length = uint32_t(a[2].toInteger());
    return r;
}

cbor::Value entryToCbor(const Entry &e, std::vector<std::string> &packs) {
    cbor::Value m = e.extra.isMap() ? e.extra : cbor::Value::map();
    m.insert("n", Index::nameOf(e.path));
    m.insert("m", e.mtime);
    m.insert("pt", e.placedAt);
    m.insert("ct", e.contentAt);
    if (e.thumbAt) m.insert("tt", e.thumbAt);
    if (e.isDir) {
        m.insert("d", true);
        m.insert("id", e.folderId);
        return m;
    }
    m.insert("s", e.size);
    m.insert("p", cbor::Value::bytes(hexPart(e.physicalName)));
    m.insert("iv", cbor::Value::bytes(e.iv));
    if (e.thumb.valid() || e.thumb.story.valid()) m.insert("t", e.thumb.toCbor(false));
    if (e.poster.valid()) m.insert("tp", refToCbor(e.poster, packs));
    if (e.story.valid()) m.insert("ts", refToCbor(e.story, packs));
    if (e.noThumb) m.insert("nt", true);
    return m;
}

bool entryFromCbor(cbor::Value m, const std::string &parent, const std::vector<std::string> &packs, Entry *e) {
    if (!m.isMap()) m = cbor::Value::map();  // QCborValue::toMap() of anything else
    const std::string name = m.take("n").toString();
    if (name.empty() || name.find('/') != std::string::npos || name == "." || name == "..") return false;
    e->path = (parent == "/" ? std::string() : parent) + '/' + name;
    e->mtime = m.take("m").toInteger();
    e->placedAt = m.take("pt").toInteger();
    e->contentAt = m.take("ct").toInteger();
    e->thumbAt = m.take("tt").toInteger();
    e->isDir = m.take("d").toBool();
    if (e->isDir) {
        e->folderId = m.take("id").toString();
        e->extra = std::move(m);
        return !e->folderId.empty();
    }
    e->size = m.take("s").toInteger();
    const std::string p = m.take("p").toByteArray();
    e->iv = m.take("iv").toByteArray();
    if (p.size() != 16 || e->iv.size() != size_t(kIvSize)) return false;
    e->physicalName = "file_" + toHex(p);
    e->thumb = thumb::Record::fromCbor(m.take("t"));
    e->poster = refFromCbor(m.take("tp"), packs);
    e->story = refFromCbor(m.take("ts"), packs);
    e->noThumb = m.take("nt").toBool();
    e->extra = std::move(m);
    return true;
}

std::string tombPage(const std::string &folderId, const std::vector<std::pair<std::string, int64_t>> &tombs) {
    cbor::Value list = cbor::Value::array();
    for (const auto &t : tombs) list.a.push_back(cbor::Value::array({t.first, t.second}));
    return cbor::encode(cbor::Value::map({{"v", 2}, {"f", folderId}, {"x", list}}));
}

std::string pageBytes(const std::string &folderId, const std::vector<const Entry *> &entries) {
    std::vector<std::string> packs;
    cbor::Value list = cbor::Value::array();
    for (const Entry *e : entries) list.a.push_back(entryToCbor(*e, packs));
    cbor::Value packList = cbor::Value::array();
    for (const std::string &p : packs) packList.a.emplace_back(p);
    return cbor::encode(cbor::Value::map({{"v", 2}, {"f", folderId}, {"pk", packList}, {"e", list}}));
}

bool startsWith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }

}  // namespace

// ── Keys and the header ──

bool Keys::derive() {
    index = crypto::hkdfSha256(vault, "myshell-vault v2 index", kKeySize);
    thumbs = crypto::hkdfSha256(vault, "myshell-vault v2 thumbnails", kKeySize);
    files = crypto::hkdfSha256(vault, "myshell-vault v2 files", kKeySize);
    return index.size() == size_t(kKeySize) && thumbs.size() == size_t(kKeySize) && files.size() == size_t(kKeySize);
}

void Keys::wipe() {
    for (std::string *k : {&vault, &index, &thumbs, &files}) crypto::wipe(*k);
}

bool isV2(const std::string &file) {
    return file.size() >= size_t(kHeaderSize) && file.compare(0, kMagicSize, kHeaderMagic, kMagicSize) == 0;
}

bool headerParams(const std::string &file, KdfParams *p) {
    if (!isV2(file)) return false;
    p->memKiB = getU32(file, 6);
    p->iterations = getU32(file, 10);
    p->lanes = getU32(file, 14);
    return true;
}

std::string newHeader(const std::string &password, Keys *keys, const KdfParams &params) {
    keys->vault = crypto::randomBytes(kKeySize);
    if (!keys->derive()) return {};
    return headerFor(keys->vault, password, params);
}

std::string rewrapHeader(const Keys &keys, const std::string &newPassword, const KdfParams &params) {
    return headerFor(keys.vault, newPassword, params);
}

bool openHeader(const std::string &file, const std::string &password, Keys *keys, std::string *why) {
    if (!isV2(file)) return false;
    if (uint8_t(file[4]) != kHeaderVersion || uint8_t(file[5]) != kKdfArgon2id) return false;
    KdfParams p;
    headerParams(file, &p);
    // A header from anywhere mustn't make us allocate without bound.
    if (p.memKiB > (1u << 21) || p.iterations > 64 || p.lanes == 0 || p.lanes > 16) return false;
    const std::string salt = file.substr(18, kSaltSize);
    std::string kdfWhy;
    std::string kek = crypto::argon2id(password, salt, p.iterations, p.memKiB, p.lanes, &kdfWhy);
    if (kek.empty()) {
        if (why) *why = kdfWhy;
        return false;
    }
    std::string vaultKey;
    const bool ok = open(kek, file.substr(kHeaderBoundSize, kNonceSize), file.substr(0, kHeaderBoundSize),
                         file.substr(kHeaderBoundSize + kNonceSize, kKeySize + kTagSize), &vaultKey) &&
                    vaultKey.size() == size_t(kKeySize);
    crypto::wipe(kek);
    if (!ok) return false;
    keys->vault = std::move(vaultKey);
    return keys->derive();
}

// ── The master ──

std::string sealMaster(const Master &m, const std::string &header, const Keys &keys) {
    cbor::Value folders = cbor::Value::map();
    for (const auto &[id, pages] : m.folders) {
        cbor::Value list = cbor::Value::array();
        for (const std::string &p : pages) list.a.emplace_back(p);
        folders.m.emplace_back(cbor::Value(id), std::move(list));
    }
    cbor::Value packs = cbor::Value::map();
    for (const auto &[name, info] : m.packs) {
        cbor::Value p = cbor::Value::map({{"f", info.folderId}, {"s", info.size}, {"p", cbor::Value::bytes(info.prefix)}});
        if (info.story) p.insert("st", true);
        packs.m.emplace_back(cbor::Value(name), std::move(p));
    }
    const std::string body = cbor::encode(cbor::Value::map({{"v", 2},
                                                            {"g", int64_t(m.generation)},
                                                            {"r", m.rootId},
                                                            {"rm", m.rootMtime},
                                                            {"f", folders},
                                                            {"pk", packs}}));
    const std::string nonce = crypto::randomBytes(kNonceSize);
    const std::string sealed = seal(keys.index, nonce, header, qCompress(body, 6));
    if (sealed.empty() || header.size() != size_t(kHeaderSize)) return {};
    return header + nonce + sealed;
}

bool openMaster(const std::string &file, const Keys &keys, Master *m) {
    if (!isV2(file) || file.size() < size_t(kHeaderSize + kNonceSize + kTagSize)) return false;
    std::string z;
    if (!open(keys.index, file.substr(kHeaderSize, kNonceSize), file.substr(0, kHeaderSize),
              file.substr(kHeaderSize + kNonceSize), &z))
        return false;
    const cbor::Value map = cbor::decode(qUncompress(z));
    if (!map.isMap()) return false;
    Master out;
    out.generation = uint64_t(map.value("g").toInteger());
    out.rootId = map.value("r").toString();
    out.rootMtime = map.value("rm").toInteger();
    const cbor::Value &folders = map.value("f");
    if (folders.isMap())
        for (const auto &[k, v] : folders.m) {
            std::vector<std::string> pages;
            for (const cbor::Value &p : v.toArray()) pages.push_back(p.toString());
            out.folders[k.toString()] = std::move(pages);
        }
    const cbor::Value &packs = map.value("pk");
    if (packs.isMap())
        for (const auto &[k, v] : packs.m) {
            PackInfo info;
            info.folderId = v.value("f").toString();
            info.size = v.value("s").toInteger();
            info.prefix = v.value("p").toByteArray();
            info.story = v.value("st").toBool();
            if (info.prefix.size() == size_t(kPackPrefixSize)) out.packs[k.toString()] = info;
        }
    if (out.rootId.empty()) return false;
    *m = std::move(out);
    return true;
}

// ── Pages and packs ──

std::string sealPage(const std::string &name, const std::string &plain, const Keys &keys) {
    const std::string magic(kPageMagic, kMagicSize);
    const std::string nonce = crypto::randomBytes(kNonceSize);
    const std::string sealed = seal(keys.index, nonce, magic + name, qCompress(plain, 6));
    return sealed.empty() ? std::string() : magic + nonce + sealed;
}

std::string openPage(const std::string &name, const std::string &file, const Keys &keys) {
    const std::string magic(kPageMagic, kMagicSize);
    if (!startsWith(file, magic) || file.size() < size_t(kMagicSize + kNonceSize + kTagSize)) return {};
    std::string z;
    if (!open(keys.index, file.substr(kMagicSize, kNonceSize), magic + name, file.substr(kMagicSize + kNonceSize), &z))
        return {};
    return qUncompress(z);
}

PackWriter::PackWriter(std::string name, const Keys &keys)
    : name_(std::move(name)), keys_(keys), prefix_(crypto::randomBytes(kPackPrefixSize)) {
    bytes_ = std::string(kPackMagic, kMagicSize) + prefix_;
}

std::pair<uint32_t, uint32_t> PackWriter::add(const std::string &plain) {
    const uint32_t offset = uint32_t(bytes_.size());
    const std::string sealed = seal(keys_.thumbs, packNonce(prefix_, offset), packAad(name_), plain);
    bytes_ += sealed;
    return {offset, uint32_t(sealed.size())};
}

std::string openPackItem(const std::string &packName, const std::string &prefix, uint32_t offset,
                         const std::string &sealed, const Keys &keys) {
    std::string plain;
    if (prefix.size() != size_t(kPackPrefixSize) ||
        !open(keys.thumbs, packNonce(prefix, offset), packAad(packName), sealed, &plain))
        return {};
    return plain;
}

void ctrXor(const std::string &key, const std::string &iv, uint64_t offset, char *data, size_t length) {
    // The counter for the block offset is in: the IV plus the block number, as one 128-bit
    // big-endian number (what OpenSSL's CTR increments, so a whole-file pass and a seek agree).
    unsigned char counter[kIvSize];
    std::memcpy(counter, iv.data(), std::min<size_t>(iv.size(), kIvSize));
    uint64_t add = offset / 16;
    for (int i = kIvSize - 1; i >= 0 && add; --i) {
        const uint64_t sum = uint64_t(counter[i]) + (add & 0xff);
        counter[i] = uint8_t(sum);
        add = (add >> 8) + (sum >> 8);
    }
    crypto::ctr(key, counter, reinterpret_cast<unsigned char *>(data), length, size_t(offset % 16));
}

std::string newPhysicalName(const char *prefix) { return std::string(prefix) + toHex(crypto::randomBytes(16)); }

std::string newFolderId() { return toHex(crypto::randomBytes(8)); }

std::string objectPath(const std::string &name) {
    if (startsWith(name, "file_")) return "f/" + name.substr(5, 2) + '/' + name;
    if (startsWith(name, "idx_")) return "i/" + name;
    if (startsWith(name, "tpk_")) return "t/" + name;
    return name;
}

// ── The index ──

std::string Index::normalize(const std::string &path) {
    std::string p = path;
    if (p.empty() || p[0] != '/') p.insert(p.begin(), '/');
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    for (size_t at; (at = p.find("//")) != std::string::npos;) p.erase(at, 1);
    return p;
}

std::string Index::parentOf(const std::string &path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos || slash == 0 ? std::string("/") : path.substr(0, slash);
}

std::string Index::nameOf(const std::string &path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void Index::initEmpty() {
    byPhysicalStale_ = true;
    entries_.clear();
    tombs_.clear();
    Entry root;
    root.path = "/";
    root.isDir = true;
    root.folderId = newFolderId();
    root.mtime = root.placedAt = root.contentAt = nowMs();
    entries_[root.path] = root;
}

std::string Index::rootId() const {
    const auto it = entries_.find("/");
    return it == entries_.end() ? std::string() : it->second.folderId;
}

int64_t Index::rootMtime() const {
    const auto it = entries_.find("/");
    return it == entries_.end() ? 0 : it->second.mtime;
}

bool Index::fromPages(const std::string &rootId, int64_t rootMtime,
                      const std::unordered_map<std::string, std::vector<std::string>> &pages) {
    if (rootId.empty()) return false;
    EntryMap entries;
    std::unordered_map<std::string, Tombstone> tombs;
    Entry root;
    root.path = "/";
    root.isDir = true;
    root.folderId = rootId;
    root.mtime = rootMtime;
    entries[root.path] = root;
    std::unordered_set<std::string> seen{rootId};
    std::vector<std::pair<std::string, std::string>> queue{{root.path, rootId}};  // path, folder id
    for (size_t qi = 0; qi < queue.size(); ++qi) {
        const std::string dir = queue[qi].first;
        const std::string folderId = queue[qi].second;
        const auto pit = pages.find(folderId);
        if (pit == pages.end()) continue;
        for (const std::string &page : pit->second) {
            const cbor::Value m = cbor::decode(page);
            for (const cbor::Value &t : m.value("x").toArray()) {
                const auto &a = t.toArray();
                if (a.size() == 2) tombs[a[0].toString()] = Tombstone{a[1].toInteger(), folderId};
            }
            std::vector<std::string> packs;
            for (const cbor::Value &p : m.value("pk").toArray()) packs.push_back(p.toString());
            for (const cbor::Value &v : m.value("e").toArray()) {
                Entry e;
                if (!entryFromCbor(v, dir, packs, &e)) continue;
                if (e.isDir) {
                    if (seen.count(e.folderId)) continue;  // a folder can be in one place only
                    seen.insert(e.folderId);
                    queue.emplace_back(e.path, e.folderId);
                }
                entries[e.path] = std::move(e);
            }
        }
    }
    entries_ = std::move(entries);
    tombs_ = std::move(tombs);
    byPhysicalStale_ = true;
    return true;
}

std::unordered_map<std::string, std::vector<std::string>> Index::toPages() const {
    // Children by folder, in name order (the map's own order).
    std::unordered_map<std::string, std::vector<const Entry *>> byParent;
    for (const auto &[path, e] : entries_) {
        if (path == "/") continue;
        byParent[parentOf(path)].push_back(&e);
    }
    // Tombstones by folder, oldest gone.
    const int64_t keepFrom = nowMs() - kTombstoneMs;
    std::unordered_map<std::string, std::vector<std::pair<std::string, int64_t>>> tombsByFolder;
    for (const auto &[id, t] : tombs_)
        if (t.at >= keepFrom) tombsByFolder[t.folderId].emplace_back(id, t.at);
    std::unordered_map<std::string, std::vector<std::string>> out;
    for (const auto &[path, dir] : entries_) {
        if (!dir.isDir) continue;
        std::vector<std::string> &pages = out[dir.folderId];
        const auto kit = byParent.find(path);
        std::vector<const Entry *> page;
        if (kit != byParent.end()) {
            for (const Entry *e : kit->second) {
                page.push_back(e);
                const bool cut = page.size() >= kMaxPage ||
                                 (page.size() >= kMinPage && fnv1a(nameOf(e->path)) % kPageSpread == 0);
                if (cut) {
                    pages.push_back(pageBytes(dir.folderId, page));
                    page.clear();
                }
            }
        }
        if (!page.empty()) pages.push_back(pageBytes(dir.folderId, page));
        if (auto t = tombsByFolder.find(dir.folderId); t != tombsByFolder.end() && !t->second.empty()) {
            auto list = t->second;
            std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
                if (a.first != b.first) return Utf16Less()(a.first, b.first);
                return a.second < b.second;
            });
            pages.push_back(tombPage(dir.folderId, list));
        }
    }
    return out;
}

const Entry *Index::find(const std::string &path) const {
    const auto it = entries_.find(path);
    return it == entries_.end() ? nullptr : &it->second;
}

Entry *Index::find(const std::string &path) {
    const auto it = entries_.find(path);
    return it == entries_.end() ? nullptr : &it->second;
}

Entry *Index::findPhysical(const std::string &physicalName) {
    if (byPhysicalStale_) {
        byPhysical_.clear();
        for (const auto &[path, e] : entries_)
            if (!e.isDir) byPhysical_[e.physicalName] = path;
        byPhysicalStale_ = false;
    }
    const auto it = byPhysical_.find(physicalName);
    return it == byPhysical_.end() ? nullptr : find(it->second);
}

bool Index::isDir(const std::string &path) const {
    const Entry *e = find(path);
    return e && e->isDir;
}

std::vector<std::string> Index::children(const std::string &dir) const {
    std::vector<std::string> out;
    const std::string prefix = dir == "/" ? dir : dir + '/';
    for (auto it = entries_.lower_bound(prefix); it != entries_.end() && startsWith(it->first, prefix); ++it) {
        const std::string rest = it->first.substr(prefix.size());
        if (!rest.empty() && rest.find('/') == std::string::npos) out.push_back(rest);
    }
    return out;
}

bool Index::hasChildren(const std::string &dir) const {
    const std::string prefix = dir == "/" ? dir : dir + '/';
    auto it = entries_.lower_bound(prefix);
    if (it != entries_.end() && it->first == "/") ++it;
    return it != entries_.end() && startsWith(it->first, prefix);
}

std::vector<const Entry *> Index::descendants(const std::string &dir) const {
    std::vector<const Entry *> out;
    const std::string prefix = dir == "/" ? dir : dir + '/';
    for (auto it = entries_.lower_bound(prefix); it != entries_.end() && startsWith(it->first, prefix); ++it)
        if (it->first != "/") out.push_back(&it->second);
    return out;
}

void Index::ensureAncestors(const std::string &path, int64_t at) {
    for (std::string p = parentOf(path); !entries_.count(p); p = parentOf(p)) {
        Entry d;
        d.path = p;
        d.isDir = true;
        d.folderId = newFolderId();
        d.mtime = d.placedAt = d.contentAt = at;
        entries_[p] = d;
        if (p == "/") break;
    }
}

void Index::insert(const Entry &e) {
    byPhysicalStale_ = true;
    const int64_t at = nowMs();
    Entry c = e;
    if (c.isDir && c.folderId.empty()) c.folderId = newFolderId();
    c.placedAt = c.contentAt = at;
    if (c.thumbAt == 0 && (c.poster.valid() || c.noThumb)) c.thumbAt = at;
    tombs_.erase(c.id());
    entries_[c.path] = c;
    ensureAncestors(c.path, at);
}

void Index::remove(const std::string &path) {
    byPhysicalStale_ = true;
    const auto it = entries_.find(path);
    if (it == entries_.end() || path == "/") return;
    const auto parent = entries_.find(parentOf(path));
    tombs_[it->second.id()] = Tombstone{nowMs(), parent == entries_.end() ? std::string() : parent->second.folderId};
    entries_.erase(it);
}

void Index::drop(const std::string &path) {
    byPhysicalStale_ = true;
    entries_.erase(path);
}

void Index::rename(const std::string &from, const std::string &to) {
    const Entry *src = find(from);
    if (!src || from == "/") return;
    byPhysicalStale_ = true;
    std::vector<Entry> moved;
    Entry top = *src;
    top.path = to;
    top.placedAt = nowMs();
    if (top.isDir) {
        const std::string prefix = from + '/';
        std::vector<std::string> old;
        for (auto it = entries_.lower_bound(prefix); it != entries_.end() && startsWith(it->first, prefix); ++it) {
            Entry e = it->second;
            e.path = to + it->first.substr(from.size());
            moved.push_back(std::move(e));
            old.push_back(it->first);
        }
        for (const std::string &k : old) entries_.erase(k);
    }
    entries_.erase(from);
    entries_[to] = top;
    for (const Entry &e : moved) entries_[e.path] = e;
    ensureAncestors(to, top.placedAt);
}

void Index::touch(const std::string &path, int parts) {
    Entry *e = find(path);
    if (!e) return;
    const int64_t at = nowMs();
    if (parts & Placement) e->placedAt = at;
    if (parts & Content) e->contentAt = at;
    if (parts & Thumbnail) e->thumbAt = at;
}

namespace {

// An entry as the merge sees it: in a folder (by id), by name.
struct Node {
    Entry e;
    std::string parentId, name;
};

std::unordered_map<std::string, Node> nodesOf(const EntryMap &entries) {
    std::unordered_map<std::string, std::string> folderAt;  // path -> folder id
    for (const auto &[path, e] : entries)
        if (e.isDir) folderAt[path] = e.folderId;
    std::unordered_map<std::string, Node> out;
    for (const auto &[path, e] : entries) {
        if (path == "/") continue;
        const auto f = folderAt.find(Index::parentOf(path));
        out[e.id()] = Node{e, f == folderAt.end() ? std::string() : f->second, Index::nameOf(path)};
    }
    return out;
}

// Which side's part wins: the later change; on a tie, the same choice on every device.
bool laterPart(int64_t a, int64_t b, const std::string &aKey, const std::string &bKey) {
    return a != b ? a > b : aKey > bKey;
}

std::string placementKey(const Node &n) { return n.parentId + '/' + n.name; }

std::string contentKey(const Entry &e) { return std::to_string(e.size) + ':' + std::to_string(e.mtime) + ':' + e.iv; }

std::string thumbKey(const Entry &e) {
    return e.poster.pack + ':' + std::to_string(e.poster.offset) + ':' + e.story.pack + ':' + std::to_string(int(e.noThumb));
}

Node mergeNode(const Node &a, const Node &b) {
    Node out = a;
    if (laterPart(b.e.placedAt, a.e.placedAt, placementKey(b), placementKey(a))) {
        out.parentId = b.parentId;
        out.name = b.name;
        out.e.placedAt = b.e.placedAt;
    }
    if (laterPart(b.e.contentAt, a.e.contentAt, contentKey(b.e), contentKey(a.e))) {
        out.e.size = b.e.size;
        out.e.mtime = b.e.mtime;
        out.e.iv = b.e.iv;
        out.e.extra = b.e.extra;
        out.e.contentAt = b.e.contentAt;
    }
    if (laterPart(b.e.thumbAt, a.e.thumbAt, thumbKey(b.e), thumbKey(a.e))) {
        out.e.thumb = b.e.thumb;
        out.e.poster = b.e.poster;
        out.e.story = b.e.story;
        out.e.noThumb = b.e.noThumb;
        out.e.thumbAt = b.e.thumbAt;
    }
    return out;
}

// "%1 (%2)%3"
std::string numbered(const std::string &base, int k, const std::string &ext) {
    return base + " (" + std::to_string(k) + ")" + ext;
}

}  // namespace

void Index::merge(const Index &remote) {
    byPhysicalStale_ = true;
    const auto rootIt = entries_.find("/");
    const Entry root = rootIt == entries_.end() ? Entry{} : rootIt->second;
    const std::string rootId = root.folderId;
    const auto mine = nodesOf(entries_), theirs = nodesOf(remote.entries_);
    // Whatever either side had, its parts from whoever changed them last.
    std::unordered_map<std::string, Node> all = mine;
    for (const auto &[id, n] : theirs) {
        const auto m = all.find(id);
        if (m == all.end()) all[id] = n;
        else m->second = mergeNode(m->second, n);
    }
    std::unordered_map<std::string, Tombstone> tombs = tombs_;
    for (const auto &[id, t] : remote.tombs_) {
        const auto have = tombs.find(id);
        if (t.at > (have == tombs.end() ? 0 : have->second.at)) tombs[id] = t;
    }

    // Deleted after its last change: gone.
    std::unordered_map<std::string, Node> live;
    for (const auto &[id, n] : all) {
        const auto t = tombs.find(id);
        if (t == tombs.end() || t->second.at < n.e.changedAt()) live[id] = n;
    }
    auto dirId = [](const std::string &folderId) { return "dir:" + folderId; };

    // Every entry in a folder that's there. A folder deleted on one side while something was put
    // in it on the other comes back; what was in a deleted folder and not changed since goes with
    // it; a folder no one has any more leaves its contents at the top.
    for (bool changed = true; changed;) {
        changed = false;
        std::vector<std::string> ids;
        ids.reserve(live.size());
        for (const auto &kv : live) ids.push_back(kv.first);
        for (const std::string &id : ids) {
            const auto n = live.find(id);
            if (n == live.end()) continue;
            const std::string pid = n->second.parentId;
            if (pid == rootId || live.count(dirId(pid))) continue;
            const auto parent = all.find(dirId(pid));
            if (parent != all.end()) {
                const auto t = tombs.find(dirId(pid));
                if (n->second.e.changedAt() > (t == tombs.end() ? 0 : t->second.at)) {
                    live[dirId(pid)] = parent->second;
                    tombs.erase(dirId(pid));
                } else {
                    live.erase(id);
                }
            } else {
                live[id].parentId = rootId;
            }
            changed = true;
        }
    }

    // A folder moved into itself (here into one, there the other into it): the one moved longest
    // ago goes to the top.
    for (auto &[key, node] : live) {
        std::unordered_set<std::string> path{key};
        std::string at = key;
        std::vector<std::string> chain{at};
        for (;;) {
            const auto cur = live.find(at);
            const std::string pid = cur == live.end() ? std::string() : cur->second.parentId;
            if (pid == rootId || pid.empty()) break;
            at = dirId(pid);
            if (path.count(at)) {
                std::string oldest = at;
                for (const std::string &c : chain)
                    if (live[c].e.placedAt < live[oldest].e.placedAt) oldest = c;
                live[oldest].parentId = rootId;
                break;
            }
            path.insert(at);
            chain.push_back(at);
        }
    }

    // One name, two entries in a folder.
    std::unordered_map<std::string, std::vector<std::string>> byName;  // parent id + "/" + name -> ids
    for (const auto &[id, n] : live) byName[n.parentId + '/' + n.name].push_back(id);
    std::unordered_map<std::string, std::unordered_set<std::string>> taken;  // parent id -> names
    for (const auto &[id, n] : live) taken[n.parentId].insert(n.name);
    std::vector<std::string> clashes;
    for (const auto &[k, ids] : byName)
        if (ids.size() > 1) clashes.push_back(k);
    std::sort(clashes.begin(), clashes.end(), Utf16Less());
    for (const std::string &key : clashes) {
        std::vector<std::string> ids = byName[key];
        // Folders become one: the one with the smallest id, everything in the others moved into it.
        std::vector<std::string> dirs;
        for (const std::string &id : ids)
            if (live[id].e.isDir) dirs.push_back(id);
        std::sort(dirs.begin(), dirs.end(), Utf16Less());
        for (size_t i = 1; i < dirs.size(); ++i) {
            const std::string from = live[dirs[i]].e.folderId, into = live[dirs[0]].e.folderId;
            for (auto &kv : live)
                if (kv.second.parentId == from) kv.second.parentId = into;
            live.erase(dirs[i]);
            ids.erase(std::remove(ids.begin(), ids.end(), dirs[i]), ids.end());
        }
        if (ids.size() < 2) continue;
        // The rest: the one placed there first keeps the name.
        std::sort(ids.begin(), ids.end(), [&](const std::string &a, const std::string &b) {
            const int64_t pa = live[a].e.placedAt, pb = live[b].e.placedAt;
            return pa != pb ? pa < pb : Utf16Less()(a, b);
        });
        for (size_t i = 1; i < ids.size(); ++i) {
            Node &n = live[ids[i]];
            std::string base = n.name, ext;
            const size_t dot = base.rfind('.');
            if (dot != std::string::npos && dot > 0 && !n.e.isDir) {
                ext = base.substr(dot);
                base.resize(dot);
            }
            auto &names = taken[n.parentId];
            std::string candidate;
            for (int k = 2;; ++k) {
                candidate = numbered(base, k, ext);
                if (!names.count(candidate)) break;
            }
            names.insert(candidate);
            n.name = candidate;
        }
    }

    // Paths again, from the top.
    std::unordered_map<std::string, std::vector<std::string>> kids;  // folder id -> ids
    for (const auto &[id, n] : live) kids[n.parentId].push_back(id);
    EntryMap out;
    Entry newRoot = root;
    const auto rr = remote.entries_.find("/");
    newRoot.mtime = std::max(root.mtime, rr == remote.entries_.end() ? int64_t(0) : rr->second.mtime);
    out["/"] = newRoot;
    std::vector<std::pair<std::string, std::string>> queue{{"/", rootId}};
    for (size_t qi = 0; qi < queue.size(); ++qi) {
        const std::string dir = queue[qi].first;
        const auto k = kids.find(queue[qi].second);
        if (k == kids.end()) continue;
        for (const std::string &id : k->second) {
            Node n = live[id];
            n.e.path = (dir == "/" ? std::string() : dir) + '/' + n.name;
            if (n.e.isDir) queue.emplace_back(n.e.path, n.e.folderId);
            out[n.e.path] = n.e;
        }
    }
    // Tombstones of what's there after all are done with.
    for (const auto &kv : live) tombs.erase(kv.first);
    entries_ = std::move(out);
    tombs_ = std::move(tombs);
}

}  // namespace format
}  // namespace vault
