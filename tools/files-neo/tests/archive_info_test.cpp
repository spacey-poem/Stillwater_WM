// archive_info.cpp on made-up archives: loose files already extracted beside it, a tarball with one
// folder and its checksum, names encrypted (passwords tried, a wrong one typed), contents encrypted,
// a name that climbs out, split parts with one missing, a comic book, a peek, a damaged zip tested.
#include "archive_info.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace files;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static std::string D;
static int sh(const std::string &cmd) { return std::system(("cd '" + D + "' && ( " + cmd + " ) >/dev/null 2>&1").c_str()); }
static void put(const std::string &rel, const std::string &bytes) {
    fs::create_directories(fs::path(D + "/" + rel).parent_path());
    std::ofstream(D + "/" + rel, std::ios::binary) << bytes;
}

static void pure() {
    CHECK(arch::naturalLess("page-2.jpg", "page-10.jpg"));
    CHECK(!arch::naturalLess("page-10.jpg", "page-2.jpg"));
    CHECK(arch::naturalLess("a", "B"));
    CHECK(arch::stemOf("/x/tidepool-2.4.1.tar.gz") == "tidepool-2.4.1");
    CHECK(arch::stemOf("/x/movie.part1.rar") == "movie");
    CHECK(arch::stemOf("/x/big.7z.001") == "big");
    CHECK(arch::isArchiveName("/x/movie.part1.rar") && !arch::isArchiveName("/x/movie.part2.rar"));
    CHECK(arch::isArchiveName("/x/big.7z.001") && !arch::isArchiveName("/x/big.7z.002"));
    CHECK(arch::formatName("gzip", "gzip", false) == "tar, gzip");
    CHECK(arch::formatName("zip", "", true) == "Comic book (ZIP)");
    CHECK(arch::formatName("Rar5", "", false) == "RAR archive");
    std::string hex, algo;
    CHECK(arch::parseChecksumLine("3f9a" + std::string(60, '0') + "  tidepool.tar.gz", "tidepool.tar.gz", &hex, &algo) && algo == "SHA-256");
    CHECK(arch::parseChecksumLine("SHA256 (tidepool.tar.gz) = " + std::string(64, 'a'), "tidepool.tar.gz", &hex, &algo));
    CHECK(arch::parseChecksumLine(std::string(32, 'b') + " *./dist/tidepool.tar.gz", "tidepool.tar.gz", &hex, &algo) && algo == "MD5");
    CHECK(!arch::parseChecksumLine(std::string(64, 'a') + "  other.tar.gz", "tidepool.tar.gz", &hex, &algo));
    arch::Item it;
    CHECK(arch::parseTarLine("-rw-r--r-- 0/0      5000 2026-12-14 13:08:35 top/two words.txt", &it));
    CHECK(it.arch == "top/two words.txt" && it.size == 5000 && it.mtime > 0 && !it.isDir);
    CHECK(arch::parseTarLine("drwxr-xr-x 0/0 0 2026-12-14 13:08:35 top/", &it) && it.isDir);
    CHECK(arch::parseTarLine("-rw-rw-r-- 1000/1000        88 2026-12-14 13:28:00.059572  tidepool/src/main.c", &it) && it.arch == "tidepool/src/main.c");
    CHECK(arch::parseTarLine("-rw-rw-r-- 1000/1000        88 2026-12-14 13:28:00.0595720  a", &it) && it.arch == " a");
    CHECK(arch::parseTarLine("lrwxrwxrwx 0/0 0 2026-12-14 13:08:35 top/link -> one.txt", &it) && it.arch == "top/link");
    arch::ComicInfo ci;
    arch::parseComicInfo("<ComicInfo><Series>Static Harbor</Series><Number>4</Number><Writer>J. Okafor</Writer>"
                         "<Penciller>R. Lind</Penciller><Year>2025</Year><Month>8</Month><Summary>Fog &amp; boats</Summary></ComicInfo>", &ci);
    CHECK(ci.series == "Static Harbor" && ci.number == "4" && ci.artist == "R. Lind" && ci.published == "Aug 2025" && ci.summary == "Fog & boats");
}

static void real() {
    // Loose photos, extracted already beside it
    for (int i = 0; i < 4; ++i) put("src/photos/IMG_" + std::to_string(i) + ".jpg", std::string(1000 + i, 'p'));
    CHECK(0 == sh("cd src/photos && 7z a -bso0 -bsp0 '../../Lisbon 2019.zip' ."));
    fs::copy(D + "/src/photos", D + "/Lisbon 2019");
    auto in = arch::read(D + "/Lisbon 2019.zip", {});
    CHECK(in.error.empty());
    CHECK(in.type == "zip" && in.files == 4 && in.topCount == 4 && in.oneFolder.empty());
    CHECK(in.extractInto == "Lisbon 2019 (2)");
    CHECK(in.extracted == D + "/Lisbon 2019" && in.extractedHave == 4 && in.extractedOf == 4);
    CHECK(in.kindBytes[3] == 1000 + 1001 + 1002 + 1003);  // Images
    CHECK(in.writable);
    // a picture peeked
    std::string bytes, err;
    int img = -1;
    for (int i = 0; i < int(in.items.size()); ++i) if (in.items[size_t(i)].path == "IMG_2.jpg") img = i;
    CHECK(img >= 0 && arch::peek(D + "/Lisbon 2019.zip", in, in.items[size_t(img)], 1 << 20, &bytes, &err) && bytes == std::string(1002, 'p'));

    // A tarball with one folder and a checksum beside it
    put("src/tidepool-2.4.1/src/main.c", "int main(void){return 0;}\n");
    put("src/tidepool-2.4.1/README.md", "# tidepool\n");
    CHECK(0 == sh("cd src && tar czf ../tidepool-2.4.1.tar.gz tidepool-2.4.1"));
    CHECK(0 == sh("sha256sum tidepool-2.4.1.tar.gz > tidepool-2.4.1.tar.gz.sha256"));
    in = arch::read(D + "/tidepool-2.4.1.tar.gz", {});
    CHECK(in.compressedTar && in.format == "tar, gzip");
    CHECK(in.oneFolder == "tidepool-2.4.1" && in.extractInto.empty());
    CHECK(in.files == 2 && in.folders == 2);
    CHECK(!in.writable);
    CHECK(in.checksum.state == arch::Checksum::Checking && in.checksum.algo == "SHA-256");
    CHECK(arch::checksum(D + "/tidepool-2.4.1.tar.gz", in.checksum).state == arch::Checksum::Match);
    int readme = -1;
    for (int i = 0; i < int(in.items.size()); ++i) if (in.items[size_t(i)].path == "tidepool-2.4.1/README.md") readme = i;
    CHECK(readme >= 0 && arch::peek(D + "/tidepool-2.4.1.tar.gz", in, in.items[size_t(readme)], 4096, &bytes, &err) && bytes == "# tidepool\n");
    put("tidepool-2.4.1.tar.gz.sha256", std::string(64, 'a') + "  tidepool-2.4.1.tar.gz\n");
    CHECK(arch::checksum(D + "/tidepool-2.4.1.tar.gz", arch::read(D + "/tidepool-2.4.1.tar.gz", {}).checksum).state == arch::Checksum::Mismatch);

    // Names encrypted: the known passwords tried; a wrong one typed
    put("src/tax/Return 2025.pdf", "%PDF-1.4 return");
    put("src/tax/Notes.txt", "Filed 27 Feb.\n");
    CHECK(0 == sh("cd src/tax && 7z a -bso0 -bsp0 -phunter2 -mhe=on '../../Tax 2025.7z' ."));
    in = arch::read(D + "/Tax 2025.7z", {});
    CHECK(in.needsPassword && !in.wrongPassword && in.items.empty() && in.namesEncrypted);
    in = arch::read(D + "/Tax 2025.7z", {"nope"}, true);
    CHECK(in.needsPassword && in.wrongPassword);
    in = arch::read(D + "/Tax 2025.7z", {"nope", "hunter2"});
    CHECK(!in.needsPassword && in.passwordUsed == 1 && in.files == 2 && in.password == "hunter2");
    int notes = -1;
    for (int i = 0; i < int(in.items.size()); ++i) if (in.items[size_t(i)].path == "Notes.txt") notes = i;
    CHECK(notes >= 0 && arch::peek(D + "/Tax 2025.7z", in, in.items[size_t(notes)], 4096, &bytes, &err) && bytes == "Filed 27 Feb.\n");

    // Contents encrypted, names in the clear
    CHECK(0 == sh("cd src/tax && 7z a -bso0 -bsp0 -tzip -pzip1 ../../locked.zip ."));
    in = arch::read(D + "/locked.zip", {});
    CHECK(in.contentEncrypted && !in.namesEncrypted && !in.needsPassword && in.files == 2 && in.password.empty());
    in = arch::read(D + "/locked.zip", {"zip1"});
    CHECK(in.password == "zip1");

    // A name that climbs out
    CHECK(0 == sh("python3 -c \"import zipfile; z=zipfile.ZipFile('evil.zip','w'); z.writestr('../escape.txt','x'); z.writestr('ok.txt','y'); z.close()\""));
    in = arch::read(D + "/evil.zip", {});
    CHECK(in.unsafeCount == 1 && in.files == 1);

    // Split parts, the second missing
    put("src/big/blob.bin", std::string(300000, 'z'));
    CHECK(0 == sh("head -c 300000 /dev/urandom > src/big/noise.bin && cd src/big && 7z a -bso0 -bsp0 -v100k -mx0 ../../big.7z ."));
    fs::remove(D + "/big.7z.002");
    in = arch::read(D + "/big.7z.001", {});
    CHECK(in.parts.size() >= 3);
    CHECK(in.missing.size() == 1 && in.missing[0] == "big.7z.002");

    // A comic book
    for (int p : {10, 2, 1}) put("src/comic/page-" + std::to_string(p) + ".jpg", "jpg" + std::to_string(p));
    put("src/comic/ComicInfo.xml", "<ComicInfo><Series>Static Harbor</Series><Number>4</Number></ComicInfo>");
    CHECK(0 == sh("cd src/comic && 7z a -bso0 -bsp0 -tzip '../../Static Harbor 04.cbz' ."));
    in = arch::read(D + "/Static Harbor 04.cbz", {});
    CHECK(in.comic && in.format == "Comic book (ZIP)");
    CHECK(in.comicInfo.pages.size() == 3 && in.items[size_t(in.comicInfo.pages[0])].path == "page-1.jpg"
          && in.items[size_t(in.comicInfo.pages[2])].path == "page-10.jpg");
    CHECK(in.comicInfo.series == "Static Harbor" && in.comicInfo.number == "4");

    // Tested: fine, then damaged
    CHECK(arch::test(D + "/Lisbon 2019.zip", {}).ok);
    CHECK(0 == sh("cp 'Lisbon 2019.zip' damaged.zip && printf 'XXXXXXXX' | dd of=damaged.zip bs=1 seek=60 conv=notrunc"));
    const auto t = arch::test(D + "/damaged.zip", {});
    CHECK(!t.ok && !t.message.empty());
    std::fprintf(stderr, "damaged: %s (%zu named)\n", t.message.c_str(), t.bad.size());

    // Not an archive at all
    put("fake.zip", "this is not a zip");
    in = arch::read(D + "/fake.zip", {});
    CHECK(!in.error.empty());
}

int main() {
    pure();
    D = (fs::temp_directory_path() / ("archive-info-test-" + std::to_string(::getpid()))).string();
    fs::remove_all(D);
    fs::create_directories(D);
    if (std::system("command -v 7z >/dev/null 2>&1") == 0) real();
    else std::fprintf(stderr, "no 7z: the real archives are skipped\n");
    fs::remove_all(D);
    if (failures) { std::fprintf(stderr, "%d failures\n", failures); return 1; }
    std::puts("archive_info_test: ok");
    return 0;
}
