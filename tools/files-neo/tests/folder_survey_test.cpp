// folder_survey.cpp on a made-up downloads folder: what's in it by kind, largest, recent, the
// downloads guess, and each clean-up group (a file in one group at most).
#include "folder_survey.hpp"
#include "file_ops.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/time.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace sv = files::survey;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static const int64_t kNow = 1765700000;  // Dec 2025

static void put(const std::string &path, size_t bytes, int64_t ageDays = 0, char fill = 'x') {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << std::string(bytes, fill);
    const int64_t t = kNow - ageDays * 86400;
    struct timeval tv[2] = {{time_t(t), 0}, {time_t(t), 0}};
    ::utimes(path.c_str(), tv);
}

static const sv::Group *group(const sv::Result &r, const std::string &id) {
    for (const auto &g : r.cleanup) if (g.id == id) return &g;
    return nullptr;
}

static bool has(const sv::Group *g, const std::string &name) {
    if (!g) return false;
    for (const auto &e : g->items) if (e.name == name) return true;
    return false;
}

// A JPEG with an EXIF block: Make, Model, DateTimeOriginal (little or big endian), then `fill` bytes
static std::string exifJpeg(const std::string &make, const std::string &model, const std::string &when, bool le, size_t fill = 0, char fc = 'p') {
    std::string t;
    auto u16 = [&](uint16_t v) { if (le) { t += char(v & 255); t += char(v >> 8); } else { t += char(v >> 8); t += char(v & 255); } };
    auto u32 = [&](uint32_t v) {
        if (le) for (int i = 0; i < 4; ++i) t += char((v >> (8 * i)) & 255);
        else for (int i = 3; i >= 0; --i) t += char((v >> (8 * i)) & 255);
    };
    // layout: header 8, IFD0 at 8 (3 entries: 2+36+4 = 42 -> 50), Exif IFD at 50 (1 entry: 2+12+4 = 18 -> 68), strings from 68
    const std::string mk = make + '\0', md = model + '\0', wh = when + '\0';
    const uint32_t sMake = 68, sModel = sMake + uint32_t(mk.size()), sWhen = sModel + uint32_t(md.size());
    t += le ? "II" : "MM";
    u16(42); u32(8);
    u16(3);
    u16(0x010F); u16(2); u32(uint32_t(mk.size())); u32(sMake);
    u16(0x0110); u16(2); u32(uint32_t(md.size())); u32(sModel);
    u16(0x8769); u16(4); u32(1); u32(50);
    u32(0);
    u16(1);
    u16(0x9003); u16(2); u32(uint32_t(wh.size())); u32(sWhen);
    u32(0);
    t += mk + md + wh;
    std::string app1 = std::string("Exif\0\0", 6) + t;
    std::string j = "\xFF\xD8";
    j += "\xFF\xE0";  // a JFIF block first
    j += std::string("\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 16);
    j += "\xFF\xE1";
    const size_t len = app1.size() + 2;
    j += char(len >> 8); j += char(len & 255);
    j += app1;
    j += "\xFF\xDA";
    j += std::string(fill, fc);
    return j;
}

static void putBytes(const std::string &path, const std::string &bytes, int64_t ageDays = 0) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
    const int64_t t = kNow - ageDays * 86400;
    struct timeval tv[2] = {{time_t(t), 0}, {time_t(t), 0}};
    ::utimes(path.c_str(), tv);
}

static int64_t local(int Y, int M, int D, int h = 0, int m = 0, int s = 0) {
    struct tm t{};
    t.tm_year = Y - 1900; t.tm_mon = M - 1; t.tm_mday = D; t.tm_hour = h; t.tm_min = m; t.tm_sec = s; t.tm_isdst = -1;
    return int64_t(std::mktime(&t));
}

static void photos(const std::string &root) {
    // EXIF on bytes: both byte orders; the maker's name joins a model that lacks it
    sv::Exif x;
    const std::string a = exifJpeg("Google", "Pixel 8 Pro", "2024:05:12 14:30:00", true);
    CHECK(sv::parseExif(reinterpret_cast<const unsigned char *>(a.data()), a.size(), &x));
    CHECK(x.camera == "Pixel 8 Pro");
    CHECK(x.taken == local(2024, 5, 12, 14, 30, 0));
    const std::string b = exifJpeg("NIKON CORPORATION", "D750", "2019:08:01 09:00:05", false);
    CHECK(sv::parseExif(reinterpret_cast<const unsigned char *>(b.data()), b.size(), &x));
    CHECK(x.camera == "NIKON D750");
    CHECK(x.taken == local(2019, 8, 1, 9, 0, 5));
    // Cut short, nonsense, no date: never read past the bytes
    for (size_t n = 0; n < a.size(); n += 7) sv::parseExif(reinterpret_cast<const unsigned char *>(a.data()), n, &x);
    const std::string junk = "\xFF\xD8\xFF\xE1\xFF\xFF" "Exif";
    CHECK(!sv::parseExif(reinterpret_cast<const unsigned char *>(junk.data()), junk.size(), &x));
    const std::string zero = exifJpeg("Canon", "Canon EOS R6", "0000:00:00 00:00:00", true);
    CHECK(sv::parseExif(reinterpret_cast<const unsigned char *>(zero.data()), zero.size(), &x));
    CHECK(x.taken == 0 && x.camera == "Canon EOS R6");

    // Dates in names
    CHECK(sv::dateFromName("IMG_20240512_143000.jpg") == local(2024, 5, 12, 14, 30, 0));
    CHECK(sv::dateFromName("PXL_20231224_081500123.jpg") == local(2023, 12, 24));   // no time: 9 digits after
    CHECK(sv::dateFromName("Screenshot from 2025-03-02 10-11-12.png") == local(2025, 3, 2, 10, 11, 12));
    CHECK(sv::dateFromName("IMG-20220101-WA0001.jpg") == local(2022, 1, 1));
    CHECK(sv::dateFromName("signal-2021-07-04-201500.jpg") == local(2021, 7, 4, 20, 15, 0));
    CHECK(sv::dateFromName("holiday.jpg") == 0);
    CHECK(sv::dateFromName("12345678.jpg") == 0);             // no month 56
    CHECK(sv::dateFromName("2024-13-01.png") == 0);
    CHECK(sv::dateFromName("v2024.05-12.png") == 0);          // the separators differ
    CHECK(sv::isScreenshot("Screen Shot 2020-01-01.png") && !sv::isScreenshot("beach.jpg"));

    // A photos folder: by its name; dates from EXIF, the name, the file; copies across its folders
    const std::string pics = root + "/Pictures";
    putBytes(pics + "/2024/beach.jpg", exifJpeg("Google", "Pixel 8 Pro", "2024:05:12 14:30:00", true, 2000), 30);
    putBytes(pics + "/2024/beach-copy.jpg", exifJpeg("Google", "Pixel 8 Pro", "2024:05:12 14:30:00", true, 2000), 20);
    putBytes(pics + "/2024/hike.jpg", exifJpeg("Google", "Pixel 8 Pro", "2024:06:01 08:00:00", true, 2100), 30);
    putBytes(pics + "/old/d750.jpg", exifJpeg("NIKON CORPORATION", "D750", "2019:08:01 09:00:05", false, 2200), 30);
    put(pics + "/IMG_20230102_101010.png", 500, 10);
    put(pics + "/Screenshot from 2025-03-02 10-11-12.png", 600, 2);            // name: 9 months old
    put(pics + "/Screenshot from 2025-12-10 10-11-12.png", 700, 2, 'q');       // days old
    put(pics + "/clip.mp4", 5000, 1);                                         // the file's time
    put(pics + "/notes.txt", 20, 1);
    sv::Options o;
    o.now = kNow;
    const sv::Result r = sv::run(pics, o);
    CHECK(r.done && !r.downloadsLike);
    CHECK(r.media.like && r.media.dated);
    CHECK(r.media.photos == 7 && r.media.videos == 1 && r.media.screenshots == 2);
    CHECK(r.media.first == local(2019, 8, 1, 9, 0, 5));
    CHECK(r.media.last == kNow - 86400);                                     // clip.mp4
    CHECK(!r.media.latest.empty() && r.media.latest[0].name == "clip.mp4");
    CHECK(r.media.latest.size() == 8);
    CHECK(r.media.cameras.size() == 2 && r.media.cameras[0].first == "Pixel 8 Pro" && r.media.cameras[0].second == 3);
    CHECK(r.media.cameras[1].first == "NIKON D750");
    bool may24 = false;
    for (const auto &[ym, n] : r.media.months) if (ym == 202405) may24 = n == 2;
    CHECK(may24);
    CHECK(r.media.months.front().first == 201908);
    const sv::Group *dup = group(r, "dup");
    CHECK(dup && dup->items.size() == 1 && dup->items[0].name == "beach-copy.jpg" && dup->items[0].note == "= 2024/beach.jpg");
    const sv::Group *shots = group(r, "shots");
    CHECK(shots && shots->items.size() == 1 && shots->items[0].name == "Screenshot from 2025-03-02 10-11-12.png");

    // By what's in it, every level: mostly pictures; a few among many documents isn't
    for (int i = 0; i < 14; ++i) put(root + "/Trip/day" + std::to_string(i % 3) + "/p" + std::to_string(i) + ".jpg", 100 + size_t(i), 5);
    put(root + "/Trip/route.gpx", 10);
    CHECK(sv::run(root + "/Trip", o).media.like);
    for (int i = 0; i < 14; ++i) put(root + "/Work/doc" + std::to_string(i) + ".pdf", 10);
    put(root + "/Work/logo.png", 10);
    CHECK(!sv::run(root + "/Work", o).media.like);
    // the XDG pictures folder, whatever its name
    o.picturesDir = root + "/Work";
    CHECK(sv::run(root + "/Work", o).media.like);
}

static void veryLarge(const std::string &root) {
    // Small thresholds stand in for 10 GB
    const std::string big = root + "/Big";
    put(big + "/web/package.json", 10);
    put(big + "/web/node_modules/left-pad/index.js", 4000);
    put(big + "/web/node_modules/huge/node_modules/inner/x.js", 3000);  // inside the outer one: not its own
    put(big + "/web/src/app.js", 300);
    put(big + "/rust/target/CACHEDIR.TAG", 10);
    put(big + "/rust/target/debug/app", 9000);
    put(big + "/cpp/build/CMakeCache.txt", 100);
    put(big + "/cpp/build/app.o", 2000);
    put(big + "/cpp/build-notes/readme.txt", 50);                   // a "build" folder without CMake's file: kept
    put(big + "/py/__pycache__/m.cpython-312.pyc", 500);
    put(big + "/py/node_modules/x.js", 700);                          // no package.json beside it: kept
    put(big + "/media/movie.mkv", 20000, 400);                        // big and a year unused
    put(big + "/media/new.mkv", 15000, 1);
    put(big + "/loose.iso", 12000, 10);
    sv::Options o;
    o.now = kNow;
    o.bigBytes = 50000;
    o.bigFiles = 1000000;
    const sv::Result r = sv::run(big, o);
    CHECK(r.done && r.big.like);
    CHECK(!r.big.top.empty() && r.big.top[0].name == "media" && r.big.top[0].bytes == 35000);
    bool mediaInside = false;
    for (const auto &[path, kids] : r.big.inside)
        if (path == big + "/media") mediaInside = kids.size() == 2 && kids[0].name == "movie.mkv";
    CHECK(mediaInside);
    CHECK(r.big.files.size() == 10 && r.big.files[0].name == "movie.mkv" && r.big.files[0].note == "media/movie.mkv");
    CHECK(r.big.files[1].name == "new.mkv" && r.big.files[2].name == "loose.iso");
    const sv::Group *build = group(r, "build");
    CHECK(build && build->items.size() == 4);
    if (build) {
        CHECK(build->items[0].name == "target" && build->items[0].bytes == 9010);
        CHECK(has(build, "node_modules") && has(build, "build") && has(build, "__pycache__"));
        for (const auto &e : build->items) CHECK(e.path != big + "/py/node_modules" && e.path != big + "/web/node_modules/huge/node_modules");
    }
    const sv::Group *oldBig = group(r, "oldbig");
    CHECK(!oldBig);  // 20 kB isn't big: 100 MB is the floor (checked by the note below)
    // 100 MB and up, a year unused (sparse: no disk); one inside a rebuildable folder goes with it
    const std::string arc = root + "/Arc";
    auto sparse = [&](const std::string &p, int64_t ageDays) {
        put(p, 1);
        fs::resize_file(p, 150u << 20);
        const int64_t t = kNow - ageDays * 86400;
        struct timeval tv[2] = {{time_t(t), 0}, {time_t(t), 0}};
        ::utimes(p.c_str(), tv);
    };
    sparse(arc + "/backup-2019.tar", 500);
    sparse(arc + "/recent.tar", 30);
    put(arc + "/proj/target/CACHEDIR.TAG", 10);
    sparse(arc + "/proj/target/big.rlib", 500);
    const sv::Result a = sv::run(arc, o);
    const sv::Group *ob = group(a, "oldbig");
    CHECK(ob && ob->items.size() == 1 && ob->items[0].name == "backup-2019.tar");
    CHECK(ob && ob->items[0].note.rfind("backup-2019.tar · last used", 0) == 0);
    CHECK(group(a, "build") && group(a, "build")->items.size() == 1);

    // Not that large: none of it
    o.bigBytes = uint64_t(1) << 40;
    const sv::Result small = sv::run(big, o);
    CHECK(!small.big.like && !group(small, "build"));
}

static void unsorted(const std::string &root) {
    const std::string desk = root + "/Stuff";
    for (int i = 0; i < 12; ++i) put(desk + "/shot" + std::to_string(i) + ".png", 100, i * 20);
    for (int i = 0; i < 10; ++i) put(desk + "/doc" + std::to_string(i) + ".pdf", 100, i * 20);
    for (int i = 0; i < 5; ++i) put(desk + "/song" + std::to_string(i) + ".mp3", 100, 3);
    put(desk + "/a.zip", 100, 3);                                  // one archive: no folder for one
    put(desk + "/thing", 100, 3);                                  // Other: stays
    put(desk + "/notes.bin", 100, 3);
    put(desk + "/Pictures/old.png", 10);                           // their folder is there already
    sv::Options o;
    o.now = kNow;
    const sv::Result r = sv::run(desk, o);
    CHECK(r.tidy.like && r.tidy.loose == 30);
    CHECK(r.tidy.stay == 3);
    CHECK(r.tidy.byKind.size() == 3);
    if (r.tidy.byKind.size() == 3) {
        CHECK(r.tidy.byKind[0].folder == "Pictures" && r.tidy.byKind[0].exists && r.tidy.byKind[0].names.size() == 12);
        CHECK(r.tidy.byKind[1].folder == "Documents" && !r.tidy.byKind[1].exists);
        CHECK(r.tidy.byKind[2].folder == "Audio" && r.tidy.byKind[2].names.size() == 5);
    }
    // by date: 220 days span: months, newest first
    CHECK(!r.tidy.byDate.empty() && r.tidy.byDate[0].folder.size() == 7 && r.tidy.byDate[0].folder > r.tidy.byDate.back().folder);
    size_t dated = 0;
    for (const auto &m : r.tidy.byDate) dated += m.names.size();
    CHECK(dated == 30);

    // Done: into its folders, then undone (the folder it made goes again)
    std::vector<std::pair<std::string, std::string>> moves;
    for (const auto &m : r.tidy.byKind)
        for (const auto &n : m.names) moves.emplace_back(desk + "/" + n, m.folder);
    files::ops::UndoStep step;
    CHECK(files::ops::tidy(desk, moves, &step).empty());
    CHECK(step.moves.size() == 27 && step.made.size() == 2);
    CHECK(fs::exists(desk + "/Pictures/shot0.png") && fs::exists(desk + "/Audio/song4.mp3") && !fs::exists(desk + "/doc3.pdf"));
    files::ops::UndoStep refused;
    CHECK(!files::ops::tidy(desk, {{desk + "/thing", "../escape"}}, &refused).empty());  // no folder outside
    CHECK(refused.moves.empty() && fs::exists(desk + "/thing"));
    // a one-off: made, undone, its folder gone
    files::ops::UndoStep done;
    put(desk + "/x.txt", 1);
    CHECK(files::ops::tidy(desk, {{desk + "/x.txt", "Text"}}, &done).empty());
    CHECK(files::ops::undo(done).empty());
    CHECK(fs::exists(desk + "/x.txt") && !fs::exists(desk + "/Text"));
    CHECK(files::ops::undo(step).empty());
    CHECK(fs::exists(desk + "/doc3.pdf") && !fs::exists(desk + "/Documents") && !fs::exists(desk + "/Audio") && fs::exists(desk + "/Pictures/old.png"));

    // A project's own files: not a mess
    for (int i = 0; i < 20; ++i) put(root + "/Proj/f" + std::to_string(i) + ".c", 10);
    for (int i = 0; i < 5; ++i) put(root + "/Proj/p" + std::to_string(i) + ".png", 10);
    for (int i = 0; i < 5; ++i) put(root + "/Proj/d" + std::to_string(i) + ".md", 10);
    CHECK(!sv::run(root + "/Proj", o).tidy.like);
}

int main() {
    char tmpl[] = "/tmp/folder-survey-test-XXXXXX";
    const std::string root = mkdtemp(tmpl);
    const std::string dl = root + "/Downloads";

    put(dl + "/code-1.96.rpm", 3000, 5);
    put(dl + "/new-tool.rpm", 2000, 5);
    put(dl + "/blender-4.3.tar.xz", 5000, 3);
    put(dl + "/blender-4.3/bin/blender", 7000, 3);
    put(dl + "/blender-4.3/README", 100, 3);
    put(dl + "/fonts.zip", 400, 2);                    // no folder beside it
    put(dl + "/ubuntu.iso.part", 900, 1);              // stopped a day ago
    put(dl + "/live.crdownload", 900, 0);              // still coming (now)
    put(dl + "/report.pdf", 1234, 10, 'r');
    put(dl + "/report (1).pdf", 1234, 9, 'r');         // a copy
    put(dl + "/report-other.pdf", 1234, 9, 's');       // same size, other bytes
    put(dl + "/tax-2024.zip", 600, 200);               // unused for months
    put(dl + "/photo.jpg", 300, 0);
    put(dl + "/.hidden", 50, 400);

    sv::Options o;
    o.now = kNow;
    o.downloadsDir = "/nowhere";
    o.installed = [](const std::string &p) { return p.find("code-1.96") != std::string::npos ? std::string("installed 1.96.2") : std::string(); };
    int posts = 0;
    o.progress = [&](const sv::Result &) { ++posts; };
    const sv::Result r = sv::run(dl, o);

    CHECK(r.done);
    CHECK(!r.truncated);
    CHECK(posts >= 1);
    CHECK(r.topLevel == 12);                           // .hidden left out
    CHECK(r.downloadsLike);                            // by its name
    CHECK(r.byKind[sv::Installers] == 5000);
    CHECK(r.byKind[sv::Archives] == 5000 + 400 + 600);
    CHECK(r.byKind[sv::Documents] == 1234 * 3);
    CHECK(r.byKind[sv::Images] == 300);
    CHECK(r.byKind[sv::Other] == 7000 + 100 + 900 + 900);  // README and the binary have no kind; partials are Other
    CHECK(r.total == 5000 + 5000 + 7100 + 400 + 1800 + 1234 * 3 + 600 + 300);
    CHECK(!r.largest.empty() && r.largest[0].name == "blender-4.3" && r.largest[0].bytes == 7100 && r.largest[0].isDir);
    CHECK(r.largest.size() == 5);
    CHECK(!r.recent.empty());
    CHECK(r.recent.size() == 5);

    const auto *inst = group(r, "inst");
    CHECK(has(inst, "code-1.96.rpm"));
    CHECK(!has(inst, "new-tool.rpm"));
    CHECK(inst && inst->items[0].note == "installed 1.96.2");
    CHECK(has(group(r, "arch"), "blender-4.3.tar.xz"));
    CHECK(!has(group(r, "arch"), "fonts.zip"));
    CHECK(has(group(r, "part"), "ubuntu.iso.part"));
    CHECK(!has(group(r, "part"), "live.crdownload"));
    const auto *dup = group(r, "dup");
    CHECK(has(dup, "report (1).pdf"));
    CHECK(!has(dup, "report.pdf"));
    CHECK(!has(dup, "report-other.pdf"));
    CHECK(dup && dup->items.size() == 1 && dup->items[0].note == "= report.pdf");
    CHECK(has(group(r, "old"), "tax-2024.zip"));
    CHECK(!has(group(r, "old"), "photo.jpg"));
    // One group each, and the total adds up
    uint64_t sum = 0;
    size_t n = 0;
    for (const auto &g : r.cleanup) { sum += g.bytes; n += g.items.size(); }
    CHECK(sum == r.cleanupBytes);
    CHECK(n == 5);

    // Hidden files shown: counted and listed
    o.hidden = true;
    CHECK(sv::run(dl, o).topLevel == 13);
    o.hidden = false;

    // Another name, few fetched files: not a downloads folder, no clean-up
    put(root + "/Notes/a.md", 10);
    put(root + "/Notes/b.md", 10);
    put(root + "/Notes/x.zip", 10);
    const sv::Result notes = sv::run(root + "/Notes", o);
    CHECK(!notes.downloadsLike);
    CHECK(notes.cleanup.empty());
    // ...but it is the XDG downloads folder
    o.downloadsDir = root + "/Notes/";
    CHECK(sv::run(root + "/Notes", o).downloadsLike);

    // Shallow: the top level only (folders count as 0 bytes)
    o.shallow = true;
    const sv::Result sh = sv::run(dl, o);
    CHECK(sh.shallow && sh.byKind[sv::Other] == 900 + 900);
    o.shallow = false;

    // The cap: the top level is still whole, the numbers a floor
    o.maxEntries = 3;
    const sv::Result cap = sv::run(dl, o);
    CHECK(cap.truncated && cap.topLevel == 12);
    o.maxEntries = 300000;

    // Cancelled: nothing more, not done
    o.cancelled = [] { return true; };
    put(dl + "/many/dir/f", 1);
    for (int i = 0; i < 600; ++i) put(dl + "/many/f" + std::to_string(i), 1);
    CHECK(!sv::run(dl, o).done);

    photos(root);
    veryLarge(root);
    unsorted(root);

    CHECK(sv::kindOf("a.TAR.GZ") == sv::Archives);
    CHECK(sv::kindOf("x.AppImage") == sv::Installers);
    CHECK(sv::kindOf("noext") == sv::Other);
    CHECK(sv::ago(kNow - 3 * 3600, kNow) == "3 hours ago");
    CHECK(sv::ago(kNow - 100 * 86400, kNow) == "3 months ago");

    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("folder_survey_test: ok\n");
    return failures ? 1 : 0;
}
