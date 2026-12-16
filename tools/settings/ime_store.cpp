#include "ime_store.hpp"
#include "services/disk_cleanup.hpp"
#include "util/machine_config.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {
namespace {

constexpr size_t kReviewBatch = 20;

std::string env(const char *name) {
    const char *v = getenv(name);
    return v ? v : "";
}
std::string home() { return env("HOME"); }

std::string lowerStr(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
bool exists(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0;
}
bool executable(const std::string &p) { return access(p.c_str(), X_OK) == 0; }
void mkdirs(const std::string &dir) {
    for (size_t i = 1; i <= dir.size(); ++i)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0755);
}
std::string dirOf(const std::string &p) { return p.substr(0, p.rfind('/')); }

std::vector<std::string> readLines(const std::string &path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}
std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t from = 0;
    for (size_t at; (at = s.find(sep, from)) != std::string::npos; from = at + 1) out.push_back(s.substr(from, at - from));
    out.push_back(s.substr(from));
    return out;
}
// Whole-file replace through a temporary in the same directory.
bool writeAtomic(const std::string &pathIn, const std::string &data) {
    const std::string path = stillwater::writeTarget(pathIn);  // through a machine setting's link (phase 6)
    mkdirs(dirOf(path));
    const std::string tmp = path + ".tmp" + std::to_string(getpid());
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        if (!out) return false;
        out << data;
        if (!out.flush()) return false;
    }
    return rename(tmp.c_str(), path.c_str()) == 0;
}
// Appends lines, first ending an unterminated last line (Enchant's format).
bool appendLines(const std::string &path, const std::vector<std::string> &lines) {
    mkdirs(dirOf(path));
    bool needsNewline = false;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        if (fseek(f, -1, SEEK_END) == 0) needsNewline = fgetc(f) != '\n';
        fclose(f);
    }
    std::ofstream out(path, std::ios::app | std::ios::binary);
    if (!out) return false;
    if (needsNewline) out << '\n';
    for (const auto &l : lines) out << l << '\n';
    return bool(out.flush());
}
std::string stampOf(const std::string &p) {
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) return "-;";
    return std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + ":" + std::to_string(st.st_size) + ";";
}

std::vector<std::string> agentArgv(const std::string &prompt) {
    const std::string override = env("MYSHELL_ADVISOR_AGENT");  // tests: a stand-in
    if (!override.empty()) return {override, "--sandbox", "--output-format", "text", "-p", prompt};
    const auto cfg = stillwater::svc::DiskCleanup::loadAgentConfig();
    std::string id;
    const std::string exe = stillwater::svc::DiskCleanup::resolveAgentCommand(cfg, &id);
    if (exe.empty() || id.empty()) return {};
    return stillwater::svc::DiskCleanup::buildAgentArgv(id, exe, prompt, false);
}

bool hasAgent() {
    const std::string override = env("MYSHELL_ADVISOR_AGENT");
    if (!override.empty()) return true;
    const auto cfg = stillwater::svc::DiskCleanup::loadAgentConfig();
    std::string id;
    return !stillwater::svc::DiskCleanup::resolveAgentCommand(cfg, &id).empty();
}

std::string lastLine(const std::string &s) {
    const std::string t = trim(s);
    const size_t nl = t.rfind('\n');
    return nl == std::string::npos ? t : t.substr(nl + 1);
}

}  // namespace

ImeStore::ImeStore() {
    const std::string override = env("MYSHELL_INPUT_CONF");
    const std::string machine = stillwater::machinePath("input.conf");
    confPath_ = !override.empty() ? override : !machine.empty() ? machine : home() + "/.config/myshell/input.conf";
    enchantDir_ = env("ENCHANT_CONFIG_DIR");
    if (enchantDir_.empty()) {
        std::string config = env("XDG_CONFIG_HOME");
        if (config.empty()) config = home() + "/.config";
        enchantDir_ = config + "/enchant";
    }
    std::string data = env("XDG_DATA_HOME");
    if (data.empty()) data = home() + "/.local/share";
    userDir_ = data + "/MyShell/autocorrect";
    dataDir_ = env("MYSHELL_AUTOCORRECT_DATA");
    if (dataDir_.empty()) dataDir_ = "/usr/local/share/myshell-autocorrect";
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    for (const auto &line : readLines(userDir_ + "/removed-words.txt")) {
        const auto f = split(line, '\t');
        if (!f[0].empty()) removed_[f[0]] = f.size() > 1 ? std::atoll(f[1].c_str()) : 0;
    }
    for (const auto &line : readLines(userDir_ + "/reviews.tsv")) {
        const auto f = split(line, '\t');
        if (f.size() >= 2 && !f[0].empty()) reviews_[f[0]] = f[1];
    }
    refresh(true);
}

ImeStore::~ImeStore() {
    if (const int p = reviewPid_.load()) kill(p, SIGKILL);
    if (const int p = medicalPid_.load()) kill(p, SIGKILL);
    if (reviewThread_.joinable()) reviewThread_.join();
    if (medicalThread_.joinable()) medicalThread_.join();
    if (wakeFd_ >= 0) close(wakeFd_);
    if (hunDestroy_) {
        if (hunUS_) hunDestroy_(hunUS_);
        if (hunGB_) hunDestroy_(hunGB_);
    }
    if (hunLib_) dlclose(hunLib_);
}

void ImeStore::signal() {
    const uint64_t one = 1;
    if (write(wakeFd_, &one, sizeof one) < 0) {}
}

bool ImeStore::refresh(bool force) {
    std::string stamp;
    for (const char *f : {"/en_US.dic", "/en_GB.dic"}) stamp += stampOf(enchantDir_ + f);
    for (const char *f : {"/suggestions.tsv", "/decisions.txt", "/decisions.txt.processing", "/dicts/en_med_glut.dic"})
        stamp += stampOf(userDir_ + f);
    stamp += stampOf(confPath_);
    if (!force && stamp == stamp_) return false;
    stamp_ = stamp;
    load();
    return true;
}

void ImeStore::load() {
    autocorrect_ = true;       // not created yet: the default (on) stands
    sentenceGestures_ = false; // default: off
    autoclose_ = true;         // default: on
    for (const auto &line : readLines(confPath_)) {
        const auto t = trim(line);
        if (t.rfind("MYSHELL_AUTOCORRECT_ENABLED=", 0) == 0) autocorrect_ = t.substr(28) != "0";
        else if (t.rfind("MYSHELL_SENTENCE_GESTURES_ENABLED=", 0) == 0) sentenceGestures_ = t.substr(34) != "0";
        else if (t.rfind("MYSHELL_AUTOCLOSE_ENABLED=", 0) == 0) autoclose_ = t.substr(26) != "0";
    }

    personal_.clear();
    personalLower_.clear();
    personalByLower_.clear();
    std::set<std::string> seen;
    for (const char *f : {"/en_US.dic", "/en_GB.dic"})
        for (const auto &line : readLines(enchantDir_ + f)) {
            const auto w = trim(line);
            if (w.empty() || w[0] == '#' || !seen.insert(w).second) continue;
            personal_.push_back(w);
            const auto l = lowerStr(w);
            personalLower_.insert(l);
            personalByLower_.emplace(l, w);
        }
    std::sort(personal_.begin(), personal_.end(), [](const std::string &a, const std::string &b) {
        const auto la = lowerStr(a), lb = lowerStr(b);
        return la != lb ? la < lb : a < b;
    });

    medical_ = exists(userDir_ + "/dicts/en_med_glut.dic");

    // Words answered but not yet taken in by the daemon (it reads
    // decisions.txt the next time you type) stay hidden.
    std::set<std::string> decided;
    for (const char *f : {"/decisions.txt", "/decisions.txt.processing"})
        for (const auto &line : readLines(userDir_ + f)) decided.insert(split(line, '\t')[0]);
    suggestions_.clear();
    std::set<std::string> listed;
    for (const auto &line : readLines(userDir_ + "/suggestions.tsv")) {
        const auto f = split(line, '\t');
        if (f.size() < 3) continue;
        const auto &w = f[0];
        if (w.empty() || listed.count(w) || decided.count(w) || seen.count(w)) continue;
        listed.insert(w);
        const auto r = reviews_.find(w);
        suggestions_.push_back({w, f[1], r == reviews_.end() ? "" : r->second});
    }
}

void ImeStore::setConfFlag(const std::string &key, bool on) {
    const std::string prefix = key + "=";
    const std::string entry = prefix + (on ? "1" : "0");
    std::vector<std::string> lines = readLines(confPath_);
    bool found = false;
    for (auto &l : lines)
        if (trim(l).rfind(prefix, 0) == 0) {
            l = entry;
            found = true;
        }
    if (!found) {
        if (lines.empty()) lines.push_back("# MyShell input settings.");
        lines.push_back(entry);
    }
    std::string data;
    for (const auto &l : lines) data += l + "\n";
    writeAtomic(confPath_, data);
}

void ImeStore::setAutocorrect(bool on) {
    setConfFlag("MYSHELL_AUTOCORRECT_ENABLED", on);  // the shell watches it and starts/stops myshell-autocorrect
    autocorrect_ = on;
}

void ImeStore::setSentenceGestures(bool on) {
    setConfFlag("MYSHELL_SENTENCE_GESTURES_ENABLED", on);
    sentenceGestures_ = on;
}

void ImeStore::setAutoclose(bool on) {
    setConfFlag("MYSHELL_AUTOCLOSE_ENABLED", on);
    autoclose_ = on;
}

std::vector<std::string> ImeStore::search(const std::string &query, size_t limit, size_t &total) const {
    const auto q = lowerStr(trim(query));
    std::vector<std::string> prefix, inner;
    for (const auto &w : personal_) {
        const auto l = lowerStr(w);
        const size_t at = q.empty() ? 0 : l.find(q);
        if (at == 0) prefix.push_back(w);
        else if (at != std::string::npos) inner.push_back(w);
    }
    total = prefix.size() + inner.size();
    prefix.insert(prefix.end(), inner.begin(), inner.end());
    if (prefix.size() > limit) prefix.resize(limit);
    return prefix;
}

void ImeStore::loadGeneral() {
    generalLoaded_ = true;
    for (const char *lib : {"libhunspell-1.7.so.0", "libhunspell.so.0", "libhunspell.so"})
        if (!hunLib_) hunLib_ = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (hunLib_) {
        using Create = void *(*)(const char *, const char *);
        using AddDic = int (*)(void *, const char *);
        auto create = reinterpret_cast<Create>(dlsym(hunLib_, "Hunspell_create"));
        auto addDic = reinterpret_cast<AddDic>(dlsym(hunLib_, "Hunspell_add_dic"));
        hunSpell_ = reinterpret_cast<int (*)(void *, const char *)>(dlsym(hunLib_, "Hunspell_spell"));
        hunDestroy_ = reinterpret_cast<void (*)(void *)>(dlsym(hunLib_, "Hunspell_destroy"));
        if (create && hunSpell_ && hunDestroy_) {
            for (const std::string &base : {enchantDir_ + "/hunspell/en_US", std::string("/usr/share/hunspell/en_US"),
                                           std::string("/usr/share/myspell/en_US"), std::string("/usr/share/myspell/dicts/en_US")})
                if (!hunUS_ && exists(base + ".dic")) hunUS_ = create((base + ".aff").c_str(), (base + ".dic").c_str());
            if (exists("/usr/share/hunspell/en_GB.dic")) hunGB_ = create("/usr/share/hunspell/en_GB.aff", "/usr/share/hunspell/en_GB.dic");
            // The vocabulary lists (medical, ...), read with en_US's affix rules as the corrector does.
            if (hunUS_ && addDic)
                if (DIR *d = opendir((userDir_ + "/dicts").c_str())) {
                    while (dirent *e = readdir(d)) {
                        const std::string n = e->d_name;
                        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".dic") == 0) addDic(hunUS_, (userDir_ + "/dicts/" + n).c_str());
                    }
                    closedir(d);
                }
        }
    }
    // The corrector's lexicon (en_US.freq: "word count" lines) counts as English too.
    std::ifstream in(dataDir_ + "/en_US.freq");
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        lexicon_.insert(line.substr(0, line.find(' ')));
    }
}

bool ImeStore::generalAccepts(const std::string &word) {
    if (!generalLoaded_) loadGeneral();
    if (hunUS_ && hunSpell_(hunUS_, word.c_str())) return true;
    if (hunGB_ && hunSpell_(hunGB_, word.c_str())) return true;
    if (lexicon_.count(word)) return true;
    // "English" stands for "english" typed at a sentence start, not the reverse.
    if (!word.empty() && std::isupper(static_cast<unsigned char>(word[0]))) {
        std::string l = word;
        l[0] = char(std::tolower(static_cast<unsigned char>(l[0])));
        if (lexicon_.count(l)) return true;
    }
    return false;
}

ImeStore::Known ImeStore::known(const std::string &raw, std::string *match) {
    const auto word = trim(raw);
    if (word.empty()) return Known::No;
    if (const auto it = personalByLower_.find(lowerStr(word)); it != personalByLower_.end()) {
        if (match) *match = it->second;
        return Known::Personal;
    }
    return generalAccepts(word) ? Known::General : Known::No;
}

std::string ImeStore::check(const std::string &raw) {
    const auto word = trim(raw);
    if (word.empty()) return "Type a word first.";
    if (std::any_of(word.begin(), word.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }))
        return "One word at a time, without spaces.";
    if (word.size() > 64) return "That's too long for a single word.";
    std::string match;
    switch (known(word, &match)) {
    case Known::Personal: return match == word ? "Already in your dictionary." : "Already in your dictionary as “" + match + "”.";
    case Known::General: return "Already in the general dictionary.";
    case Known::No: break;
    }
    return {};
}

std::string ImeStore::add(const std::string &raw) {
    if (auto err = check(raw); !err.empty()) return err;
    const auto word = trim(raw);
    const std::string path = enchantDir_ + "/en_US.dic";
    if (!appendLines(path, {word})) return "Couldn't write " + path;
    if (removed_.erase(word)) saveRemovals();
    if (std::any_of(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return s.word == word; }))
        writeDecision(word, "added");
    refresh(true);
    return {};
}

void ImeStore::remove(const std::string &word) {
    // Remembered, or the shell's browser sync would bring it straight back
    // from a Chrome/Firefox list still holding it.
    removed_[word] = int64_t(time(nullptr));
    saveRemovals();
    for (const char *f : {"/en_US.dic", "/en_GB.dic"}) {
        const std::string path = enchantDir_ + f;
        const auto lines = readLines(path);
        std::string kept;
        bool found = false;
        for (const auto &l : lines) {
            if (trim(l) == word) found = true;
            else kept += l + "\n";
        }
        if (found) writeAtomic(path, kept);
    }
    refresh(true);
}

void ImeStore::saveRemovals() const {
    std::string data;
    for (const auto &[w, t] : removed_) data += w + "\t" + std::to_string(t) + "\n";
    writeAtomic(userDir_ + "/removed-words.txt", data);
}

void ImeStore::saveReviews() const {
    std::string data;
    for (const auto &[w, note] : reviews_) data += w + "\t" + note + "\n";
    writeAtomic(userDir_ + "/reviews.tsv", data);
}

void ImeStore::writeDecision(const std::string &word, const std::string &action) {
    appendLines(userDir_ + "/decisions.txt", {word + "\t" + action});
    suggestions_.erase(std::remove_if(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return s.word == word; }),
                       suggestions_.end());
}

void ImeStore::accept(const std::string &word) {
    if (add(word).empty()) return;     // also recorded the decision
    writeDecision(word, "added");      // already known: answered all the same
}
void ImeStore::reject(const std::string &word) { writeDecision(word, "never"); }
void ImeStore::dismiss(const std::string &word) { writeDecision(word, "dismissed"); }

// ── agy ──

bool ImeStore::reviewAvailable() const {
    if (reviewThread_.joinable()) return false;
    const bool any = std::any_of(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return !reviews_.count(s.word); });
    return any && hasAgent();
}

void ImeStore::review() {
    if (reviewThread_.joinable()) return;
    if (!hasAgent()) return;
    reviewQueue_.clear();
    for (const auto &s : suggestions_)
        if (!reviews_.count(s.word)) reviewQueue_.push_back(s.word);
    if (reviewQueue_.empty()) return;
    reviewTotal_ = int(reviewQueue_.size());
    reviewAdded_ = reviewSkipped_ = reviewRejected_ = 0;
    reviewState_ = "running";
    reviewText_ = "Starting…";
    nextBatch();
}

void ImeStore::nextBatch() {
    if (reviewQueue_.empty()) {
        std::string text;
        if (!reviewAdded_ && !reviewSkipped_ && !reviewRejected_) text = "Nothing to decide.";
        else {
            text = "Added " + std::to_string(reviewAdded_) + ", left " + std::to_string(reviewSkipped_) + " for you.";
            if (reviewRejected_)
                text += " " + std::to_string(reviewRejected_) + (reviewRejected_ == 1 ? " was" : " were") + " already in the dictionary.";
        }
        endReview(true, text);
        return;
    }
    const size_t n = std::min(kReviewBatch, reviewQueue_.size());
    std::vector<std::string> batch(reviewQueue_.begin(), reviewQueue_.begin() + ptrdiff_t(n));
    reviewQueue_.erase(reviewQueue_.begin(), reviewQueue_.begin() + ptrdiff_t(n));
    const int last = reviewTotal_ - int(reviewQueue_.size());
    reviewText_ = "Looking at words " + std::to_string(last - int(n) + 1) + "–" + std::to_string(last) + " of " +
                  std::to_string(reviewTotal_) + "…";

    std::string words = "[";
    for (const auto &w : batch) {
        std::string source;
        for (const auto &s : suggestions_)
            if (s.word == w) source = s.source;
        if (words.size() > 1) words += ",";
        words += "{\"word\":" + stillwater::json::quote(w) + ",\"how\":" +
                 stillwater::json::quote(source == "undo" ? "the user undid autocorrect's change to it" : "typed on several days") + "}";
    }
    words += "]";
    const std::string prompt =
        "You are curating the personal spelling dictionary of one person: a surgeon who also writes software (Linux, Qt/QML, C++, "
        "Wayland, web tooling). Below are lowercase words their autocorrect noticed. For each decide: "
        "\"add\" = a real word, medical or technical term, product/tool/command name or abbreviation they plausibly meant "
        "exactly as spelled; \"skip\" = a typo, misspelling, run-together or garbled word, or anything doubtful. "
        "Be conservative: adding a typo makes autocorrect stop fixing it. For \"skip\", the reason says what it was "
        "probably meant to be. Do not use any tools and do not read any files. Reply with only one JSON object: "
        "{\"words\":[{\"word\":\"...\",\"verdict\":\"add\"|\"skip\",\"reason\":\"at most 8 words\"}]} "
        "covering every word exactly once.\n\nWords: " + words;

    std::string cwd = env("XDG_RUNTIME_DIR");
    if (cwd.empty()) cwd = "/tmp";
    batch_ = batch;
    reviewDone_ = false;
    const std::vector<std::string> argv = agentArgv(prompt);
    if (argv.empty()) {
        endReview(false, "No CLI agent configured.");
        return;
    }
    reviewThread_ = std::thread([this, argv, cwd] {
        reviewRun_ = run(argv, cwd, 4 * 60 * 1000, &reviewPid_);
        reviewDone_ = true;
        signal();
    });
}

void ImeStore::finishBatch(const std::vector<std::string> &batch, const Run &r) {
    const std::string text = r.exited && r.code == 0 ? r.out : std::string();
    const std::string error = !r.started ? "the helper couldn't start" : lastLine(r.err);
    // One JSON object; a sentence or a code fence around it is tolerated.
    const size_t from = text.find('{'), to = text.rfind('}');
    stillwater::json::Value o;
    if (from != std::string::npos && to != std::string::npos && to > from) o = stillwater::json::parse(text.substr(from, to - from + 1));
    const stillwater::json::Value *answers = o.isObject() ? o.get("words") : nullptr;
    if (!answers || !answers->isArray() || answers->a.empty()) {
        endReview(false, error.empty() ? "The helper's answer wasn't usable." : "The helper failed: " + error);
        return;
    }
    // Only this batch's words count, each once; a word left out stays undecided.
    std::set<std::string> done;
    for (const auto &a : answers->a) {
        if (!a.isObject()) continue;
        const std::string word = a.str("word"), verdict = a.str("verdict");
        if (std::find(batch.begin(), batch.end(), word) == batch.end() || done.count(word)) continue;
        if (verdict == "add") {
            done.insert(word);
            // Already in the personal or the general dictionary: nothing to
            // add, so the suggestion is rejected (agy isn't told).
            if (known(word) != Known::No) {
                ++reviewRejected_;
                reject(word);
                continue;
            }
            reviews_[word] = "";
            ++reviewAdded_;
            accept(word);
        } else if (verdict == "skip") {
            done.insert(word);
            std::string reason = trim(a.str("reason"));
            std::replace_if(reason.begin(), reason.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
            if (reason.size() > 80) reason.resize(80);
            if (reason.empty()) reason = "Looks like a typo";
            reviews_[word] = reason;
            ++reviewSkipped_;
        }
    }
    saveReviews();
    refresh(true);
    nextBatch();
}

void ImeStore::endReview(bool ok, const std::string &text) {
    reviewQueue_.clear();
    reviewState_ = ok ? "done" : "failed";
    reviewText_ = text;
    // Words decided before a failure stay decided; say so.
    if (!ok && (reviewAdded_ || reviewSkipped_ || reviewRejected_))
        reviewText_ += " Added " + std::to_string(reviewAdded_) + " and left " + std::to_string(reviewSkipped_) + " before that.";
}

// ── medical vocabulary ──

void ImeStore::setMedical(bool on) {
    if (medicalThread_.joinable() || on == medical_) return;
    const std::string script = dataDir_ + "/install-medical-dict.sh";
    if (!executable(script)) {
        medicalError_ = "The medical dictionary installer isn't installed — run build.sh.";
        return;
    }
    medicalError_.clear();
    medicalTarget_ = on;
    medicalDone_ = false;
    std::vector<std::string> argv{script};
    if (!on) argv.push_back("--remove");
    medicalThread_ = std::thread([this, argv] {
        medicalRun_ = run(argv, {}, 10 * 60 * 1000, &medicalPid_);
        medicalDone_ = true;
        signal();
    });
}

bool ImeStore::take() {
    uint64_t n;
    while (read(wakeFd_, &n, sizeof n) > 0) {}
    bool changed = false;
    if (reviewDone_.exchange(false)) {
        reviewThread_.join();
        finishBatch(batch_, reviewRun_);
        changed = true;
    }
    if (medicalDone_.exchange(false)) {
        medicalThread_.join();
        const Run &r = medicalRun_;
        if (!r.exited || r.code != 0) {
            const std::string output = trim(r.out + r.err);
            medicalError_ = output.find("curl") != std::string::npos ? "Couldn't download the medical dictionary — check your connection."
                            : output.empty() ? "The medical dictionary installer failed."
                                             : lastLine(output);
        }
        // New vocabulary: the general check reloads with it.
        if (hunDestroy_) {
            if (hunUS_) hunDestroy_(hunUS_);
            if (hunGB_) hunDestroy_(hunGB_);
        }
        hunUS_ = hunGB_ = nullptr;
        lexicon_.clear();
        generalLoaded_ = false;
        refresh(true);
        changed = true;
    }
    return changed;
}

// Runs argv with stdout and stderr captured; killed after timeoutMs. On a
// worker thread: only fork-safe calls between fork and exec.
ImeStore::Run ImeStore::run(const std::vector<std::string> &argv, const std::string &cwd, int timeoutMs, std::atomic<int> *pidOut) {
    Run r;
    int out[2], err[2];
    if (pipe2(out, O_CLOEXEC) < 0) return r;
    if (pipe2(err, O_CLOEXEC) < 0) { close(out[0]); close(out[1]); return r; }
    std::vector<char *> args;
    for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) { close(out[0]); close(out[1]); close(err[0]); close(err[1]); return r; }
    if (pid == 0) {
        if (!cwd.empty() && chdir(cwd.c_str()) < 0) _exit(127);
        const int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        execvp(args[0], args.data());
        _exit(127);
    }
    pidOut->store(pid);
    close(out[1]);
    close(err[1]);
    r.started = true;
    timespec start{};
    clock_gettime(CLOCK_MONOTONIC, &start);
    pollfd fds[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
    int open = 2;
    bool killed = false;
    char buf[4096];
    while (open > 0) {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const long elapsed = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
        if (elapsed >= timeoutMs) { kill(pid, SIGKILL); killed = true; break; }
        const int ready = poll(fds, 2, int(std::min<long>(timeoutMs - elapsed, 1000)));
        if (ready < 0 && errno != EINTR) break;
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t got = read(fds[i].fd, buf, sizeof buf);
            if (got > 0) (i ? r.err : r.out).append(buf, size_t(got));
            else if (got == 0 || errno != EINTR) { close(fds[i].fd); fds[i].fd = -1; --open; }
        }
    }
    for (auto &f : fds)
        if (f.fd >= 0) close(f.fd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    pidOut->store(0);
    if (!killed && WIFEXITED(status)) {
        r.exited = true;
        r.code = WEXITSTATUS(status);
        if (r.code == 127 && r.out.empty() && r.err.empty()) r.started = false;
    }
    return r;
}

}  // namespace settings
