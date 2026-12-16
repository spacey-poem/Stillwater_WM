// sevenzip.cpp: a listing's text parsed, names made paths and judged safe, and real 7z runs on
// made-up archives (zip, a 7z with its names encrypted, a tar.gz).
#include "sevenzip.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void parsing() {
    const std::string text =
        "\n7-Zip [64] 23.01\n\nListing archive: x.zip\n\n--\nPath = x.zip\nType = zip\nPhysical Size = 300\nComment = hello\n\n"
        "----------\nPath = a/b.txt\nFolder = -\nSize = 12\nPacked Size = 10\nModified = 2019-06-14 10:22:33\n"
        "Attributes = A\nCRC = 3610A686\nEncrypted = -\nMethod = Deflate\n\n"
        "Path = a\nFolder = +\nSize = 0\nPacked Size = 0\nModified = 2019-06-14 10:22:00\nAttributes = D\n\n"
        "Path = ../evil\nSize = 3\nBlock = 2\nEncrypted = +\n\n";
    const auto l = sevenzip::parse(text);
    CHECK(l.props.at("Type") == "zip");
    CHECK(l.props.at("Comment") == "hello");
    CHECK(l.entries.size() == 3);
    CHECK(l.entries[0].path == "a/b.txt" && l.entries[0].size == 12 && l.entries[0].packed == 10);
    CHECK(l.entries[0].hasCrc && l.entries[0].crc == 0x3610A686u);
    CHECK(l.entries[0].method == "Deflate" && !l.entries[0].isDir && l.entries[0].mtime > 0);
    CHECK(l.entries[1].isDir);
    CHECK(l.entries[2].encrypted && l.entries[2].block == 2);
}

static void names() {
    CHECK(sevenzip::pathFor("./a//b/") == "/a/b");
    CHECK(sevenzip::pathFor("a/../b").empty());
    CHECK(sevenzip::pathFor(".").empty());
    CHECK(sevenzip::unsafeName("../x"));
    CHECK(sevenzip::unsafeName("a/../../x"));
    CHECK(sevenzip::unsafeName("a\\..\\..\\x"));
    CHECK(!sevenzip::unsafeName("a/../x"));
    CHECK(!sevenzip::unsafeName("a/b..c"));
    CHECK(sevenzip::reason("blah\nERROR: Can not open the file as archive\n") == "Can not open the file as archive");
}

static int sh(const std::string &cmd) { return std::system(cmd.c_str()); }

static void real(const std::string &sz) {
    const fs::path dir = fs::temp_directory_path() / ("sevenzip-test-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir / "src/top");
    std::ofstream(dir / "src/top/one.txt") << "one\n";
    std::ofstream(dir / "src/top/two.txt") << std::string(5000, 'x');
    const std::string d = dir.string();
    CHECK(sh("cd '" + d + "/src' && '" + sz + "' a -bso0 -bsp0 ../plain.zip top >/dev/null") == 0);
    auto l = sevenzip::list(sz, d + "/plain.zip", {});
    CHECK(sevenzip::succeeded(l.code));
    CHECK(l.props["Type"] == "zip");
    CHECK(l.entries.size() == 3);
    bool sawTwo = false;
    for (auto &e : l.entries) if (e.path == "top/two.txt") { sawTwo = true; CHECK(e.size == 5000 && e.packed > 0 && e.packed < 5000); }
    CHECK(sawTwo);

    // names encrypted: listing needs the password, a wrong one says so
    CHECK(sh("cd '" + d + "/src' && '" + sz + "' a -bso0 -bsp0 -psecret -mhe=on ../hidden.7z top >/dev/null") == 0);
    l = sevenzip::list(sz, d + "/hidden.7z", "wrong");
    CHECK(sevenzip::isPasswordError(l.err));
    CHECK(l.entries.empty());
    l = sevenzip::list(sz, d + "/hidden.7z", "secret");
    CHECK(sevenzip::succeeded(l.code) && l.entries.size() == 3);

    // a tar.gz is one file, the tar, to 7-Zip
    CHECK(sh("cd '" + d + "/src' && tar czf ../t.tar.gz top") == 0);
    l = sevenzip::list(sz, d + "/t.tar.gz", {});
    CHECK(sevenzip::isCompressedTar(l));

    // a file's bytes out (what a peek does)
    std::string out;
    {
        FILE *f = std::tmpfile();
        CHECK(sevenzip::succeeded(sevenzip::run(sz, {"e", "-so", "--", d + "/plain.zip", "top/one.txt"}, {}, fileno(f))));
        std::rewind(f);
        char buf[64];
        size_t n = std::fread(buf, 1, sizeof buf, f);
        out.assign(buf, n);
        std::fclose(f);
    }
    CHECK(out == "one\n");
    fs::remove_all(dir);
}

int main() {
    parsing();
    names();
    const std::string sz = sevenzip::find();
    if (sz.empty()) std::fprintf(stderr, "no 7z: the real runs are skipped\n");
    else real(sz);
    if (failures) { std::fprintf(stderr, "%d failures\n", failures); return 1; }
    std::puts("sevenzip_test: ok");
    return 0;
}
