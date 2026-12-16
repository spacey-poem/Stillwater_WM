// The vault's format without a mount: CBOR as Qt writes it, qCompress, the crypto against published
// vectors, the header, master, pages, packs, CTR at any offset, and the index (pages, merge).
#include <chrono>
#include <thread>
#include "cbor.hpp"
#include "crypto.hpp"
#include "format.hpp"

#include <cstdio>
#include <cstring>
#include <string>

using namespace vault;
using namespace vault::format;

static int fails = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);           \
            ++fails;                                                          \
        }                                                                     \
    } while (0)

static std::string hex(const char *h) { return fromHex(h); }

static void testCbor() {
    using cbor::Value;
    // Insertion order, shortest integers, text keys: what QCborValue::toCbor gives.
    CHECK(toHex(cbor::encode(Value::map({{"v", 2}, {"f", "ab"}}))) == "a26176026166626162");
    CHECK(toHex(cbor::encode(Value(int64_t(-1)))) == "20");
    CHECK(toHex(cbor::encode(Value(int64_t(-500)))) == "3901f3");
    CHECK(toHex(cbor::encode(Value(int64_t(24)))) == "1818");
    CHECK(toHex(cbor::encode(Value(int64_t(1700000000000LL)))) == "1b0000018bcfe56800");
    CHECK(toHex(cbor::encode(Value(1.5))) == "fb3ff8000000000000");
    CHECK(toHex(cbor::encode(Value::bytes("\x01\x02"))) == "420102");
    CHECK(toHex(cbor::encode(Value(true))) == "f5");
    // Reading what others may write: indefinite lengths, half floats, tags.
    bool ok = false;
    Value v = cbor::decode(hex("bf6161f9 3c00 6162 9f0102ff ff"), &ok);
    CHECK(ok && v.isMap());
    CHECK(v.value("a").type == Value::Double && v.value("a").d == 1.0);
    CHECK(v.value("b").toArray().size() == 2 && v.value("b").toArray()[1].toInteger() == 2);
    v = cbor::decode(hex("c11a514b67b0"), &ok);
    CHECK(ok && v.type == Value::Tag && v.i == 1 && toHex(cbor::encode(v)) == "c11a514b67b0");
    // Truncated: nothing.
    cbor::decode(hex("a26176"), &ok);
    CHECK(!ok);
    // QCborValue's conversions
    Value m = Value::map({{"s", "x"}, {"n", 5}});
    CHECK(m.value("s").toInteger() == 0 && m.value("n").toString().empty() && m.value("missing").isUndefined());
    CHECK(m.value("n").toInteger() == 5);
    // take keeps the rest in order; insert of a new key goes last, of a known one stays in place
    Value t = Value::map({{"a", 1}, {"b", 2}, {"c", 3}});
    CHECK(t.take("b").toInteger() == 2);
    t.insert("a", 9);
    t.insert("d", 4);
    CHECK(toHex(cbor::encode(t)) == "a3616109616303616404");
}

static void testCompress() {
    // Qt's qCompress("hello"): the size, then zlib at level 6.
    CHECK(toHex(qCompress("hello")) == "0000000578" "9ccb48cdc9c90700062c0215");
    CHECK(qUncompress(hex("00000005789ccb48cdc9c90700062c0215")) == "hello");
    // A wrong size hint still comes out whole.
    CHECK(qUncompress(hex("00000001789ccb48cdc9c90700062c0215")) == "hello");
    std::string big(300000, 'z');
    CHECK(qUncompress(qCompress(big)) == big);
    CHECK(qUncompress("xx").empty());
}

static void testCrypto() {
    CHECK(crypto::available().empty());
    // NIST GCM test cases 13 and 14 (AES-256, zero key and IV).
    const std::string key(32, '\0'), iv(12, '\0');
    std::string out;
    CHECK(crypto::gcm(true, key, iv, "", "", &out) && toHex(out) == "530f8afbc74536b9a963b4f1c4cb738b");
    CHECK(crypto::gcm(true, key, iv, "", std::string(16, '\0'), &out) &&
          toHex(out) == "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919");
    std::string plain;
    CHECK(crypto::gcm(false, key, iv, "", out, &plain) && plain == std::string(16, '\0'));
    out[3] ^= 1;
    CHECK(!crypto::gcm(false, key, iv, "", out, &plain) && plain.empty());
    // RFC 5869 test case 3 (no salt, no info).
    CHECK(toHex(crypto::hkdfSha256(std::string(22, '\x0b'), "", 42)) ==
          "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
    CHECK(toHex(crypto::sha256("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // Argon2id: libargon2 and OpenSSL's (when both are here) agree.
    const std::string a = crypto::argon2idLib("password", "somesaltsomesalt", 2, 1024, 2);
    const std::string b = crypto::argon2idOpenssl("password", "somesaltsomesalt", 2, 1024, 2);
    CHECK(!a.empty() || !b.empty());
    if (!a.empty() && !b.empty()) CHECK(a == b);
    std::printf("argon2id: libargon2 %s, OpenSSL %s\n", a.empty() ? "no" : "yes", b.empty() ? "no" : "yes");
}

static void testCtr() {
    const std::string k = crypto::randomBytes(32);
    std::string iv(16, '\xff');  // the counter carries over every byte
    std::string whole(1000, '\0');
    for (size_t i = 0; i < whole.size(); ++i) whole[i] = char(i * 7);
    std::string enc = whole;
    ctrXor(k, iv, 0, enc.data(), enc.size());
    CHECK(enc != whole);
    // Any piece at any offset decrypts on its own.
    for (size_t off : {size_t(0), size_t(5), size_t(16), size_t(37), size_t(999)}) {
        std::string piece = enc.substr(off, 100);
        ctrXor(k, iv, off, piece.data(), piece.size());
        CHECK(piece == whole.substr(off, 100));
    }
}

static Keys testHeader() {
    const KdfParams cheap{8 * 1024, 1, 1};
    Keys keys;
    const std::string header = newHeader("correct horse", &keys, cheap);
    CHECK(header.size() == size_t(kHeaderSize) && isV2(header));
    Keys k2;
    CHECK(openHeader(header, "correct horse", &k2) && k2.vault == keys.vault && k2.files == keys.files);
    Keys k3;
    CHECK(!openHeader(header, "wrong", &k3) && !k3.valid());
    const std::string again = rewrapHeader(keys, "new one", cheap);
    Keys k4;
    CHECK(openHeader(again, "new one", &k4) && k4.vault == keys.vault);
    CHECK(!openHeader(again, "correct horse", &k4));
    KdfParams p;
    CHECK(headerParams(header, &p) && p.memKiB == 8 * 1024 && p.iterations == 1 && p.lanes == 1);
    // Keys from the vault key: three different ones, as HKDF with the Qt version's labels.
    CHECK(keys.index != keys.thumbs && keys.thumbs != keys.files);
    CHECK(keys.index == crypto::hkdfSha256(keys.vault, "myshell-vault v2 index", 32));

    // The master
    Master m;
    m.generation = 7;
    m.rootId = "00112233aabbccdd";
    m.rootMtime = 1700000000123LL;
    m.folders["00112233aabbccdd"] = {"idx_aa", "idx_bb"};
    m.packs["tpk_cc"] = PackInfo{"00112233aabbccdd", 1234, std::string(8, 'p'), true};
    const std::string sealed = sealMaster(m, header, keys);
    Master back;
    CHECK(openMaster(sealed, keys, &back));
    CHECK(back.generation == 7 && back.rootId == m.rootId && back.rootMtime == m.rootMtime);
    CHECK(back.folders == m.folders && back.packs.size() == 1 && back.packs["tpk_cc"].story && back.packs["tpk_cc"].size == 1234);
    std::string bad = sealed;
    bad[kHeaderSize + 20] ^= 1;
    CHECK(!openMaster(bad, keys, &back));

    // Pages: bound to their names.
    const std::string page = sealPage("idx_aa", "plain bytes", keys);
    CHECK(openPage("idx_aa", page, keys) == "plain bytes");
    CHECK(openPage("idx_bb", page, keys).empty());

    // Packs: each item by its range.
    PackWriter w("tpk_dd", keys);
    const auto first = w.add("poster one");
    const auto second = w.add(std::string(5000, 'q'));
    CHECK(openPackItem("tpk_dd", w.prefix(), first.first, w.bytes().substr(first.first, first.second), keys) == "poster one");
    CHECK(openPackItem("tpk_dd", w.prefix(), second.first, w.bytes().substr(second.first, second.second), keys) ==
          std::string(5000, 'q'));
    CHECK(openPackItem("tpk_ee", w.prefix(), first.first, w.bytes().substr(first.first, first.second), keys).empty());

    CHECK(objectPath("file_ab12") == "f/ab/file_ab12" && objectPath("idx_x") == "i/idx_x" && objectPath("tpk_y") == "t/tpk_y");
    CHECK(newPhysicalName("file_").size() == 37 && newFolderId().size() == 16);
    return keys;
}

static Entry fileEntry(const std::string &path, int64_t size) {
    Entry e;
    e.path = path;
    e.physicalName = newPhysicalName("file_");
    e.iv = crypto::randomBytes(16);
    e.size = size;
    e.mtime = 1700000000000LL;
    return e;
}

static void testIndex() {
    // Order as QString sorts: U+1F600 (a surrogate pair) before U+E000.
    CHECK(Utf16Less()("/\xf0\x9f\x98\x80", "/\xee\x80\x80"));
    CHECK(!Utf16Less()("/\xee\x80\x80", "/\xf0\x9f\x98\x80"));
    CHECK(Utf16Less()("/a b", "/a/b") && Utf16Less()("/a", "/a b"));

    CHECK(Index::normalize("a//b/") == "/a/b" && Index::parentOf("/a/b") == "/a" && Index::parentOf("/a") == "/" &&
          Index::nameOf("/a/b.txt") == "b.txt");

    Index ix;
    ix.initEmpty();
    ix.insert(fileEntry("/docs/report.pdf", 100));
    ix.insert(fileEntry("/docs/notes.txt", 5));
    ix.insert(fileEntry("/top.txt", 1));
    CHECK(ix.isDir("/docs") && ix.exists("/docs/report.pdf"));
    CHECK(ix.children("/") == (std::vector<std::string>{"docs", "top.txt"}));
    CHECK(ix.children("/docs") == (std::vector<std::string>{"notes.txt", "report.pdf"}));
    CHECK(ix.hasChildren("/docs") && !ix.hasChildren("/docs/notes.txt"));
    CHECK(ix.descendants("/docs").size() == 2);
    const std::string phys = ix.find("/docs/report.pdf")->physicalName;
    CHECK(ix.findPhysical(phys) && ix.findPhysical(phys)->path == "/docs/report.pdf");

    ix.rename("/docs", "/papers");
    CHECK(!ix.exists("/docs") && ix.exists("/papers/report.pdf") && ix.findPhysical(phys)->path == "/papers/report.pdf");
    ix.remove("/top.txt");
    CHECK(!ix.exists("/top.txt") && ix.tombstones().size() == 1);

    // Pages and back: the same index; and the same bytes again (pages are named by their hash).
    const auto pages = ix.toPages();
    Index back;
    CHECK(back.fromPages(ix.rootId(), ix.rootMtime(), pages));
    CHECK(back.entries().size() == ix.entries().size() && back.exists("/papers/notes.txt"));
    CHECK(back.find("/papers/report.pdf")->iv == ix.find("/papers/report.pdf")->iv);
    CHECK(back.tombstones().size() == 1);
    CHECK(back.toPages() == pages);

    // An entry as the Qt version lays it out: extra keys first, then n m pt ct d id.
    Entry dir;
    dir.path = "/a";
    dir.isDir = true;
    dir.folderId = "x";
    dir.mtime = 1, dir.placedAt = 2, dir.contentAt = 3;
    Index one;
    one.initEmpty();
    // (straight into a page: fromPages with a hand-made one, then toPages must give it back)
    const std::string handMade = fromHex("a4617602616661726270" "6b80616581a6616e6161616d01627074026263740361" "64f5626964" "6178");
    Index hm;
    CHECK(hm.fromPages("r", 0, {{"r", {handMade}}}));
    CHECK(hm.isDir("/a") && hm.find("/a")->folderId == "x" && hm.find("/a")->placedAt == 2);
    const auto hmPages = hm.toPages();
    CHECK(hmPages.at("r").size() == 1 && hmPages.at("r")[0] == handMade);
    // Unknown keys survive, ahead of the known ones as QCborMap keeps them.
    const std::string withExtra = fromHex("a4617602616661726270" "6b80616581a7" "6378797a" "07" "616e6161616d01627074026263740361" "64f5626964" "6178");
    Index ex;
    CHECK(ex.fromPages("r", 0, {{"r", {withExtra}}}));
    CHECK(ex.toPages().at("r")[0] == withExtra);

    // Merge: a rename here and a delete there of something else; a clash of names.
    // (each change a few milliseconds after the last: a tie would be settled by keys, not time)
    auto later = [] { std::this_thread::sleep_for(std::chrono::milliseconds(3)); };
    later();
    Index a = ix, b = ix;
    a.rename("/papers/notes.txt", "/papers/notes-renamed.txt");
    later();
    b.remove("/papers/report.pdf");
    a.merge(b);
    CHECK(a.exists("/papers/notes-renamed.txt") && !a.exists("/papers/notes.txt") && !a.exists("/papers/report.pdf"));
    Index c = ix, d = ix;
    c.insert(fileEntry("/same.txt", 1));
    d.insert(fileEntry("/same.txt", 2));
    c.merge(d);
    CHECK(c.exists("/same.txt") && c.exists("/same (2).txt"));
    // Merging twice changes nothing more.
    const size_t n = c.entries().size();
    c.merge(d);
    CHECK(c.entries().size() == n);
}

static void testThumbRecord() {
    thumb::Record r;
    r.kind = thumb::Kind::Video;
    r.srcW = 1920, r.srcH = 1080, r.durationMs = 60000;
    r.hash = "hashbytes";
    r.poster = "webp";
    r.posterW = 256, r.posterH = 144;
    r.story.cols = 6, r.story.rows = 6, r.story.frameW = 192, r.story.frameH = 108;
    r.story.timesMs = {0, 1000, 2000};
    r.story.image = "sprite";
    const thumb::Record back = thumb::Record::fromCbor(r.toCbor(true));
    CHECK(back.kind == r.kind && back.srcW == 1920 && back.poster == "webp" && back.story.image == "sprite" &&
          back.story.timesMs.size() == 3);
    const thumb::Record lean = thumb::Record::fromCbor(r.toCbor(false));
    CHECK(lean.poster.empty() && lean.story.image.empty() && lean.story.valid() && lean.hash == "hashbytes");
    CHECK(r.story.layoutString() == "6,6,192,108;0,1000,2000");
}

int main() {
    testCbor();
    testCompress();
    testCrypto();
    testCtr();
    testHeader();
    testIndex();
    testThumbRecord();
    if (fails) {
        std::printf("%d failed\n", fails);
        return 1;
    }
    std::printf("vault_format_test: all passed\n");
    return 0;
}
