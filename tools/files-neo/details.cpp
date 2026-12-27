#include "details.hpp"
#include "file_ops.hpp"
#include "fs_model.hpp"
#include "fsguard.hpp"

#include "include/codec/SkCodec.h"
#include "include/codec/SkEncodedOrigin.h"
#include "include/core/SkData.h"

#include <chrono>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace files {
namespace fs = std::filesystem;

namespace {

std::string userName(uid_t uid) {
    struct passwd pw{}, *res = nullptr;
    char buf[4096];
    if (getpwuid_r(uid, &pw, buf, sizeof buf, &res) == 0 && res) return pw.pw_name;
    return std::to_string(uid);
}
std::string groupName(gid_t gid) {
    struct group gr{}, *res = nullptr;
    char buf[4096];
    if (getgrgid_r(gid, &gr, buf, sizeof buf, &res) == 0 && res) return gr.gr_name;
    return std::to_string(gid);
}

// An image's size as shown: from its header, EXIF rotation applied
std::string imageDims(const std::string &path) {
    auto data = SkData::MakeFromFileName(path.c_str());  // mapped: only the header is read
    if (!data) return {};
    auto codec = SkCodec::MakeFromData(data);
    if (!codec) return {};
    int w = codec->dimensions().width(), h = codec->dimensions().height();
    if (SkEncodedOriginSwapsWidthHeight(codec->getOrigin())) std::swap(w, h);
    return std::to_string(w) + " × " + std::to_string(h);
}

void publish(const std::shared_ptr<Details::Shared> &sh, uint64_t gen, const Details::Info &info,
             const std::function<void()> &wake) {
    {
        std::lock_guard l(sh->mu);
        if (sh->gen.load() != gen) return;
        sh->info = info;
    }
    if (wake) wake();
}

// quiet: a re-read of what the pane already shows (the folder changed, the item grew). The old
// info stays up and only the finished one replaces it: no blanking, no totals counting up from
// zero again every time a copy into the folder writes a little more.
void work(std::shared_ptr<Details::Shared> sh, uint64_t gen, std::vector<std::string> paths, std::string mime,
          std::string key, bool quiet, std::function<void()> wake) {
    Details::Info info;
    info.key = key;
    auto alive = [&] { return sh->gen.load() == gen; };
    auto progress = [&] { if (!quiet) publish(sh, gen, info, wake); };
    auto finish = [&] {
        {
            std::lock_guard l(sh->mu);
            if (sh->gen.load() != gen) return;
            sh->info = info;
            sh->running = false;
        }
        if (wake) wake();
    };
    if (paths.empty() || fsguard::stuck(paths[0])) {
        info.ready = true;
        info.stuck = !paths.empty();
        finish();
        return;
    }
    const bool single = paths.size() == 1;
    struct stat st{};
    const bool have = fsguard::statPath(paths[0], &st, false, 1500);
    if (single && have) {
        std::string owner = userName(st.st_uid);
        const std::string grp = groupName(st.st_gid);
        if (grp != owner) owner += " (group " + grp + ")";
        info.owner = owner;
        info.haveMode = true;
        info.mode = uint32_t(st.st_mode & 07777);
        info.uid = st.st_uid, info.gid = st.st_gid;
        info.isDir = S_ISDIR(st.st_mode);
        info.user = userName(st.st_uid), info.group = grp;
        info.accessed = FsModel::formatModified(st.st_atime);
        info.changed = FsModel::formatModified(st.st_ctime);
        info.created = FsModel::formatCreated(paths[0]);
        if (S_ISLNK(st.st_mode)) {
            std::error_code ec;
            info.linkTarget = fs::read_symlink(paths[0], ec).string();
            struct stat tst{};
            info.linkBroken = !fsguard::statPath(paths[0], &tst, true, 1000);
        }
        if (ops::isTrashItem(paths[0])) {
            std::string origin, deleted;
            if (ops::trashInfo(paths[0], &origin, &deleted)) {
                info.trashFrom = FsModel::collapseHome(fs::path(origin).parent_path().string());
                struct tm tmv{};
                if (!deleted.empty() && strptime(deleted.c_str(), "%Y-%m-%dT%H:%M:%S", &tmv)) {
                    tmv.tm_isdst = -1;
                    info.trashDeleted = FsModel::formatModified(int64_t(mktime(&tmv)));
                }
            }
        } else {
            info.canComment = FsModel::canComment(paths[0]);
            if (info.canComment) info.comment = FsModel::readComment(paths[0]);
        }
    }
    info.ready = true;
    // Folders get counted; a selection of files adds up at once
    bool anyDir = false;
    for (const auto &p : paths) {
        struct stat s{};
        if (fsguard::statPath(p, &s, false, 1000) && S_ISDIR(s.st_mode)) { anyDir = true; break; }
    }
    info.counting = anyDir;
    progress();
    if (!alive()) return;

    if (single && have && S_ISREG(st.st_mode) && mime.rfind("image/", 0) == 0 && !fsguard::slowReads(paths[0])) {
        info.dims = imageDims(paths[0]);
        progress();
    }
    if (!anyDir) { finish(); return; }

    // The totals, published every 150 ms as they grow
    auto last = std::chrono::steady_clock::now();
    uint64_t seen = 0;
    auto tick = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::milliseconds(150)) { last = now; progress(); }
    };
    for (const auto &p : paths) {
        if (!alive()) return;
        struct stat s{};
        if (!fsguard::statPath(p, &s, false, 1500)) continue;
        if (!S_ISDIR(s.st_mode)) {
            ++info.files;
            if (S_ISREG(s.st_mode)) info.bytes += uint64_t(s.st_size);
            continue;
        }
        // On a slow mount (Drive, a vault, an archive) every folder is a round trip: the top level only
        const bool shallow = fsguard::slowReads(p);
        info.shallow |= shallow;
        std::error_code ec;
        if (shallow) {
            struct ShallowRes { uint64_t folders = 0, files = 0, bytes = 0; };
            ShallowRes sr = fsguard::call<ShallowRes>(p, ShallowRes{}, [p] {
                ShallowRes r;
                std::error_code e1;
                fs::directory_iterator it(p, fs::directory_options::skip_permission_denied, e1);
                for (; !e1 && it != fs::directory_iterator(); it.increment(e1)) {
                    std::error_code e2;
                    const auto ls = it->symlink_status(e2);
                    if (fs::is_directory(ls)) ++r.folders;
                    else { ++r.files; if (fs::is_regular_file(ls)) r.bytes += uint64_t(it->file_size(e2)); }
                }
                return r;
            }, 3000);
            info.folders += sr.folders;
            info.files += sr.files;
            info.bytes += sr.bytes;
            progress();
            continue;
        }
        fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!alive()) return;
            if (++seen > Details::kMaxEntries) { info.truncated = true; break; }
            std::error_code e2;
            const auto ls = it->symlink_status(e2);  // a link is counted, never followed
            if (fs::is_directory(ls)) ++info.folders;
            else {
                ++info.files;
                if (fs::is_regular_file(ls)) info.bytes += uint64_t(it->file_size(e2));
            }
            tick();
        }
        if (info.truncated) break;
    }
    info.counting = false;
    info.counted = true;
    finish();
}

}  // namespace

Details::Details(std::function<void()> wake) : wake_(std::move(wake)) {}

Details::~Details() { ++sh_->gen; }

void Details::invalidate() { key_.clear(); }

Details::Info Details::get(const std::vector<std::string> &paths, const std::string &mime, int64_t stamp) {
    std::string key = std::to_string(stamp);
    for (const auto &p : paths) key += "\n" + p;
    if (key != key_) {
        std::lock_guard l(sh_->mu);
        // The same items read again: keep showing what's known, and let a read in flight finish
        // first (key_ stays old, so a later frame starts the next one; finish() wakes for it)
        const bool again = paths == paths_ && sh_->info.ready;
        if (again && sh_->running) return sh_->info;
        key_ = key;
        paths_ = paths;
        const uint64_t gen = ++sh_->gen;
        if (!again) {
            sh_->info = Info{};
            sh_->info.key = key;
        }
        sh_->running = true;
        std::thread(work, sh_, gen, paths, mime, key, again, wake_).detach();
        return sh_->info;
    }
    std::lock_guard l(sh_->mu);
    return sh_->info;
}

}  // namespace files
