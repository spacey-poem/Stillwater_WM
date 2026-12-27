#include "plugins/personal_words.hpp"

#include "util/machine_config.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <set>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::plugins {
namespace fs = std::filesystem;
namespace {

std::string env(const char *name) {
    const char *v = std::getenv(name);
    return v ? v : "";
}
std::string autocorrectDir() {
    const std::string data = env("XDG_DATA_HOME");
    return (data.empty() ? env("HOME") + "/.local/share" : data) + "/MyShell/autocorrect";
}
// Enchant's own lookup order for its folder.
std::string enchantDir() {
    if (const std::string d = env("ENCHANT_CONFIG_DIR"); !d.empty()) return d;
    const std::string config = env("XDG_CONFIG_HOME");
    return (config.empty() ? env("HOME") + "/.config" : config) + "/enchant";
}

bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool exists(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0;
}

// False only when it is there and can't be read.
bool readAll(const std::string &path, std::string &out) {
    out.clear();
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    char buf[16384];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0) out.append(buf, size_t(n));
    close(fd);
    return n == 0;
}

// The whole file replaced, never seen half written. A file that was there keeps its mode; a new one is 0600.
bool replaceFile(const std::string &pathIn, const std::string &data, std::string &error) {
    const std::string path = writeTarget(pathIn);
    struct stat st{};
    const mode_t mode = stat(path.c_str(), &st) == 0 ? st.st_mode & 0777 : 0600;
    const std::string tmp = path + ".tmp" + std::to_string(getpid());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = fd >= 0;
    for (size_t at = 0; ok && at < data.size();) {
        const ssize_t n = write(fd, data.data() + at, data.size() - at);
        if (n > 0) at += size_t(n);
        else if (errno != EINTR) ok = false;
    }
    ok = ok && fchmod(fd, mode) == 0 && fsync(fd) == 0;
    int why = errno;
    if (fd >= 0 && close(fd) != 0 && ok) ok = false, why = errno;
    if (ok && rename(tmp.c_str(), path.c_str()) != 0) ok = false, why = errno;
    if (ok) return true;
    if (fd >= 0) unlink(tmp.c_str());
    error = "Couldn't write " + path + ": " + std::strerror(why);
    return false;
}

std::string trimmed(const std::string &s) {
    const char *space = " \t\r\n\v\f";
    const size_t a = s.find_first_not_of(space);
    return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(space) - a + 1);
}
template <typename F> void eachLine(const std::string &text, F &&f) {
    for (size_t at = 0; at < text.size();) {
        const size_t nl = std::min(text.find('\n', at), text.size());
        f(text.substr(at, nl - at));
        at = nl + 1;
    }
}
// A list's words; '#' starts a comment.
std::vector<std::string> wordsOf(const std::string &text) {
    std::vector<std::string> out;
    eachLine(text, [&](const std::string &line) {
        if (std::string w = trimmed(line); !w.empty() && w[0] != '#') out.push_back(std::move(w));
    });
    return out;
}
bool readWords(const std::string &path, std::vector<std::string> &out, std::string &error) {
    std::string text;
    if (!readAll(path, text)) return error = "Couldn't read " + path, false;
    out = wordsOf(text);
    return true;
}

bool appendWords(const std::string &path, const std::vector<std::string> &words, std::string &error) {
    if (words.empty()) return true;
    std::string text;
    if (!readAll(path, text)) return error = "Couldn't read " + path, false;
    if (!text.empty() && text.back() != '\n') text += '\n';
    for (const std::string &w : words) text += w + "\n";
    return replaceFile(path, text, error);
}
// Everything else in the file stays as it is.
bool dropWords(const std::string &path, const std::set<std::string> &words, std::string &error) {
    std::string text, kept;
    if (!readAll(path, text)) return error = "Couldn't read " + path, false;
    bool found = false;
    eachLine(text, [&](const std::string &line) {
        if (words.count(trimmed(line))) found = true;
        else kept += line + "\n";
    });
    return !found || replaceFile(path, kept, error);
}

// One at a time: the daemon and Settings both write here.
class Lock {
public:
    explicit Lock(const std::string &dir) : fd_(::open((dir + "/.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)) {
        while (fd_ >= 0 && flock(fd_, LOCK_EX) != 0 && errno == EINTR) {}
    }
    ~Lock() { if (fd_ >= 0) close(fd_); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;

private:
    int fd_;
};

constexpr const char *kLearningFiles[] = {"learning.tsv", "suggestions.tsv", "decisions.txt", "removed-words.txt", "reviews.tsv"};
constexpr const char *kSharedNote = "# Words Stillwater put on GTK apps' spelling lists. While this file is here, they are shared.\n";

}  // namespace

std::string wordLanguage(std::string_view locale) {
    std::string out;
    for (char c : locale) {
        if (!letter(c)) break;
        out += char(c | 0x20);
    }
    return out.size() >= 2 && out.size() <= 8 ? out : "und";
}

// The GTK apps' lists in this language: en_US.dic, en_GB.dic.
std::vector<std::string> PersonalWords::appLists() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(enchantDir(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() > 4 && name.ends_with(".dic") && wordLanguage(name.substr(0, name.size() - 4)) == lang_ && it->is_regular_file(ec))
            out.push_back(it->path().string());
        ec.clear();
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool PersonalWords::open(std::string_view locale) {
    lang_ = wordLanguage(locale);
    locale_.clear();
    for (char c : locale) locale_ += c == '-' ? '_' : c;
    // (It names a file.)
    if (locale_.size() > 32 || !std::all_of(locale_.begin(), locale_.end(), [](char c) { return letter(c) || (c >= '0' && c <= '9') || c == '_'; }))
        locale_ = lang_;
    const std::string root = autocorrectDir() + "/lang";
    dir_ = root + "/" + lang_;
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) return false;
    chmod(root.c_str(), 0700);
    if (exists(dir_)) return true;
    const Lock lock(root);
    if (exists(dir_)) return true;  // the other one made it meanwhile
    return lang_ == "en" ? migrate(root) : mkdir(dir_.c_str(), 0700) == 0;
}

// Made whole beside its place, then renamed: a run that is cut short starts over and has lost nothing.
bool PersonalWords::migrate(const std::string &root) const {
    const std::string from = autocorrectDir(), next = root + "/.en.new";
    std::error_code ec;
    fs::remove_all(next, ec);
    if (mkdir(next.c_str(), 0700) != 0) return false;
    std::string error, text;
    std::vector<std::string> all;
    std::set<std::string> seen;
    for (const std::string &list : appLists()) {
        std::vector<std::string> some;
        if (!readWords(list, some, error)) return false;
        for (std::string &w : some)
            if (seen.insert(w).second) all.push_back(std::move(w));
    }
    if (!appendWords(next + "/words.txt", all, error)) return false;
    for (const char *name : kLearningFiles) {
        const std::string old = from + "/" + name;
        if (!exists(old)) continue;
        if (!readAll(old, text) || !replaceFile(next + "/" + name, text, error)) return false;
    }
    if (rename(next.c_str(), dir_.c_str()) != 0) return false;
    for (const char *name : kLearningFiles) unlink((from + "/" + name).c_str());  // moved
    return true;
}

bool PersonalWords::shared() const { return !dir_.empty() && exists(dir_ + "/shared.txt"); }

std::vector<std::string> PersonalWords::lists() const {
    std::vector<std::string> out{dir_ + "/words.txt"};
    if (shared())
        for (std::string &l : appLists()) out.push_back(std::move(l));
    return out;
}

std::vector<std::string> PersonalWords::words() const {
    std::vector<std::string> out, some;
    std::set<std::string> seen;
    std::string error;
    for (const std::string &l : lists()) {
        if (!readWords(l, some, error)) continue;
        for (std::string &w : some)
            if (seen.insert(w).second) out.push_back(std::move(w));
    }
    return out;
}

std::string PersonalWords::stamp() const {
    std::string out;
    for (const std::string &l : lists()) {
        struct stat st{};
        out += l;
        if (stat(l.c_str(), &st) == 0)
            out += ":" + std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + ":" + std::to_string(st.st_size);
        out += ";";
    }
    return out;
}

bool PersonalWords::add(const std::vector<std::string> &words, std::string &error) {
    const Lock lock(dir_);
    std::vector<std::string> have;
    if (!readWords(dir_ + "/words.txt", have, error)) return false;
    std::set<std::string> seen(have.begin(), have.end());
    std::vector<std::string> fresh;
    for (const std::string &raw : words)
        if (std::string w = trimmed(raw); !w.empty() && w[0] != '#' && w.find_first_of("\r\n") == std::string::npos && seen.insert(w).second)
            fresh.push_back(std::move(w));
    if (!appendWords(dir_ + "/words.txt", fresh, error)) return false;
    if (!shared()) return true;

    std::set<std::string> theirs;
    for (const std::string &l : appLists()) {
        if (!readWords(l, have, error)) return false;
        theirs.insert(have.begin(), have.end());
    }
    std::erase_if(fresh, [&](const std::string &w) { return theirs.count(w) > 0; });
    // Written down first: what we put there is always known to be ours.
    return appendWords(dir_ + "/shared.txt", fresh, error) && appendWords(enchantDir() + "/" + locale_ + ".dic", fresh, error);
}

bool PersonalWords::remove(const std::string &word, std::string &error) {
    const Lock lock(dir_);
    const std::set<std::string> one{word};
    const bool everywhere = shared();
    for (const std::string &l : lists())
        if (!dropWords(l, one, error)) return false;
    return !everywhere || dropWords(dir_ + "/shared.txt", one, error);
}

bool PersonalWords::share(bool on, std::string &error) {
    if (on == shared()) return true;
    const Lock lock(dir_);
    std::vector<std::string> mine, some;
    if (!readWords(dir_ + "/words.txt", mine, error)) return false;
    std::set<std::string> theirs;
    for (const std::string &l : appLists()) {
        if (!readWords(l, some, error)) return false;
        theirs.insert(some.begin(), some.end());
    }
    if (on) {
        std::erase_if(mine, [&](const std::string &w) { return theirs.count(w) > 0; });
        std::error_code ec;
        fs::create_directories(enchantDir(), ec);
        std::string note = kSharedNote;
        for (const std::string &w : mine) note += w + "\n";
        if (!replaceFile(dir_ + "/shared.txt", note, error)) return false;
        if (appendWords(enchantDir() + "/" + locale_ + ".dic", mine, error)) return true;
        unlink((dir_ + "/shared.txt").c_str());
        return false;
    }
    // Ours out of theirs, but first what the apps had added into ours: those words go on being known here.
    if (!readWords(dir_ + "/shared.txt", some, error)) return false;
    const std::set<std::string> ours(some.begin(), some.end()), have(mine.begin(), mine.end());
    std::vector<std::string> keep;
    for (const std::string &w : theirs)
        if (!have.count(w)) keep.push_back(w);
    if (!appendWords(dir_ + "/words.txt", keep, error)) return false;
    for (const std::string &l : appLists())
        if (!dropWords(l, ours, error)) return false;
    if (unlink((dir_ + "/shared.txt").c_str()) == 0) return true;
    error = "Couldn't remove " + dir_ + "/shared.txt: " + std::strerror(errno);
    return false;
}

size_t PersonalWords::alsoInApps() const {
    std::vector<std::string> mine, some;
    std::string error;
    if (dir_.empty() || shared() || !readWords(dir_ + "/words.txt", mine, error)) return 0;
    const std::set<std::string> ours(mine.begin(), mine.end());
    std::set<std::string> both;
    for (const std::string &l : appLists())
        if (readWords(l, some, error))
            for (const std::string &w : some)
                if (ours.count(w)) both.insert(w);
    return both.size();
}

bool PersonalWords::takeOutOfApps(std::string &error) {
    if (shared()) return true;
    const Lock lock(dir_);
    std::vector<std::string> mine;
    if (!readWords(dir_ + "/words.txt", mine, error)) return false;
    const std::set<std::string> ours(mine.begin(), mine.end());
    for (const std::string &l : appLists())
        if (!dropWords(l, ours, error)) return false;
    return true;
}

std::vector<std::string> PersonalWords::languages() {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(autocorrectDir() + "/lang", ec), end; !ec && it != end; it.increment(ec))
        if (const std::string n = it->path().filename().string(); n != "und" && wordLanguage(n) == n && it->is_directory(ec)) out.push_back(n);
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace stillwater::plugins
