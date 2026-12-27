// Input > IME: autocorrect, the learned-word suggestions, the agy review
// and the personal dictionary — a Qt-free port of the MyShell repo's
// ime/inputmanager.cpp, over the same files, so telemetry-service's
// InputManager and the myshell-autocorrect daemon see every change:
//
//   ~/.config/myshell/input.conf            MYSHELL_AUTOCORRECT_ENABLED (the shell
//                                           starts/stops the daemon on it)
//   <language's folder>/words.txt, shared.txt  the personal dictionary and whether GTK apps have it
//                                           too (libs/plugins/plugins/personal_words.hpp)
//   <language's folder>/suggestions.tsv     the daemon's queue, read only
//   <language's folder>/decisions.txt       answers, appended here
//   <language's folder>/reviews.tsv         agy's notes on words it left alone
//   <language's folder>/removed-words.txt   removals an import or a browser's list must not undo
//   <autocorrect dir>/dicts/en_med_glut.dic the medical vocabulary, when installed
//
// One language at a time: nothing of these is there before setLanguage().
//
// known() is the duplicate check: a word already in the personal
// dictionary, or one the general dictionary accepts (the language's hunspell,
// for English with the vocabulary .dic files, or its pack's lexicon) is not added
// again — not by hand, and not when agy says "add" (that suggestion is
// rejected instead, silently; agy is not told).
//
// One thread: every call is from the UI thread. agy and the medical
// installer run on worker threads; they signal fd(), and take() applies
// what they produced.
#pragma once
#include "plugins/lang_config.hpp"
#include "plugins/personal_words.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace settings {

struct ImeSuggestion {
    std::string word, source, note;  // source: "undo" | "repeat"; note: agy's reason it was left
};

struct ImeExportReport {
    bool ok = false;
    std::string error;
    size_t count = 0;
};

struct ImeImportReport {
    bool ok = false;
    std::string error;
    size_t added = 0, duplicates = 0, skippedRemoved = 0, invalid = 0;
};

struct ChromeDictInfo {
    std::string label;     // e.g. "Chrome (Default)"
    std::string rootDir;   // e.g. "~/.config/google-chrome"
    std::string dictPath;  // "<profile>/Custom Dictionary.txt"
    bool exists = false;
    bool running = false;
};

struct ChromePushReport {
    bool ok = false;
    std::string error;
    size_t added = 0, total = 0;
};

// RFC 1321 MD5 hex digest (lowercase, 32 chars) used for Chrome's checksum_v1 footer.
std::string md5Hex(const std::string &data);

class ImeStore {
public:
    ImeStore();
    ~ImeStore();
    ImeStore(const ImeStore &) = delete;
    ImeStore &operator=(const ImeStore &) = delete;

    int fd() const { return wakeFd_; }
    // Re-reads the files when any changed since the last call; true if the view changed.
    bool refresh(bool force = false);
    // Drains fd(), applies finished worker results; true if the view changed.
    bool take();

    // Whose words this is about. Not while a review or a transfer is on (languageBusy()): false then.
    bool setLanguage(const stillwater::plugins::ResolvedInputSource &source);
    const std::string &language() const { return words_.language(); }
    bool languageBusy() const { return reviewState_ == "running" || transferBusy(); }

    // Off as they start: the words are only autocorrect's. On, GTK apps' spell check has them, and theirs count here.
    bool shared() const { return shared_; }
    std::string setShared(bool on);     // the error, "" on success
    size_t alsoInApps() const { return alsoInApps_; }  // not shared, yet on GTK apps' lists
    std::string takeOutOfApps();

    bool autocorrect() const { return autocorrect_; }
    void setAutocorrect(bool on);

    bool sentenceGestures() const { return sentenceGestures_; }
    void setSentenceGestures(bool on);

    bool autoclose() const { return autoclose_; }
    void setAutoclose(bool on);

    const std::vector<std::string> &personal() const { return personal_; }  // sorted, case-insensitive
    const std::map<std::string, int64_t> &removed() const { return removed_; }
    // Up to `limit` personal words matching `query` (prefix matches first); `total` all matches.
    std::vector<std::string> search(const std::string &query, size_t limit, size_t &total) const;

    // Personal word-list transfer (UTF-8, one word per line; Chrome Custom Dictionary.txt compatible on import).
    // Import handles added words only and skips words recorded in removed-words.txt.
    ImeExportReport exportWords(const std::string &path) const;
    ImeExportReport exportRemoved(const std::string &path) const;
    ImeImportReport importWords(const std::string &path);

    enum class TransferKind { ExportWords, ExportRemoved, ImportWords };
    bool transferBusy() const { return transferThread_.joinable(); }
    const std::string &transferNote() const { return transferNote_; }
    bool transferOk() const { return transferOk_; }
    void startTransfer(TransferKind kind);

    // Host-side Google Chrome Custom Dictionary.txt sync (no plugin access to ~/.config).
    const std::vector<ChromeDictInfo> &chromeDicts() const { return chromeDicts_; }
    void refreshChromeDicts();
    ImeImportReport pullFromChrome(size_t index);
    ChromePushReport pushToChrome(size_t index);

    enum class Known { No, Personal, General };
    // `match`: how the personal dictionary spells it (case may differ).
    Known known(const std::string &word, std::string *match = nullptr);
    // Why `raw` can't be added ("" when it can).
    std::string check(const std::string &raw);
    // Adds a word; returns the error, "" on success.
    std::string add(const std::string &raw);
    std::string remove(const std::string &word);  // the error, "" on success

    const std::vector<ImeSuggestion> &suggestions() const { return suggestions_; }
    void accept(const std::string &word);   // into the dictionary (rejected if already known)
    void reject(const std::string &word);   // never ask again
    void dismiss(const std::string &word);  // not now

    // The agy review of the queue: "idle" | "running" | "done" | "failed".
    const std::string &reviewState() const { return reviewState_; }
    const std::string &reviewText() const { return reviewText_; }
    bool reviewAvailable() const;
    void review();

    bool medical() const { return medical_; }
    bool medicalBusy() const { return medicalThread_.joinable(); }
    const std::string &medicalError() const { return medicalError_; }
    void setMedical(bool on);

private:
    struct Run {
        bool started = false, exited = false;
        int code = -1;
        std::string out, err;
    };
    static Run run(const std::vector<std::string> &argv, const std::string &cwd, int timeoutMs, std::atomic<int> *pid);

    void load();
    void setConfFlag(const std::string &key, bool on);
    void writeDecision(const std::string &word, const std::string &action);
    void saveReviews() const;
    void saveRemovals() const;
    void nextBatch();
    void finishBatch(const std::vector<std::string> &batch, const Run &r);
    void endReview(bool ok, const std::string &text);
    void loadGeneral();
    void unloadGeneral();
    bool generalAccepts(const std::string &word);
    void signal();

    stillwater::plugins::PersonalWords words_;
    stillwater::plugins::ResolvedInputSource source_;
    std::string dir_;  // the language's folder, "" without one
    bool shared_ = false;
    size_t alsoInApps_ = 0;
    std::string confPath_, userDir_, dataDir_;
    std::string stamp_;
    bool autocorrect_ = true, sentenceGestures_ = false, autoclose_ = true, medical_ = false;
    std::vector<std::string> personal_;
    std::set<std::string> personalLower_;
    std::map<std::string, std::string> personalByLower_;
    std::vector<ImeSuggestion> suggestions_;
    std::map<std::string, std::string> reviews_;
    std::map<std::string, int64_t> removed_;

    std::string reviewState_ = "idle", reviewText_;
    std::vector<std::string> reviewQueue_;
    int reviewTotal_ = 0, reviewAdded_ = 0, reviewSkipped_ = 0, reviewRejected_ = 0;

    // the general dictionary, loaded on first use
    bool generalLoaded_ = false;
    void *hunLib_ = nullptr;
    std::vector<void *> hun_;
    int (*hunSpell_)(void *, const char *) = nullptr;
    void (*hunDestroy_)(void *) = nullptr;
    std::set<std::string> lexicon_;

    int wakeFd_ = -1;
    std::thread reviewThread_, medicalThread_, transferThread_;
    std::atomic<int> reviewPid_{0}, medicalPid_{0};
    std::atomic<bool> reviewDone_{false}, medicalDone_{false}, transferDone_{false}, transferStop_{false};
    std::vector<std::string> batch_;
    Run reviewRun_, medicalRun_;
    bool medicalTarget_ = false;
    std::string medicalError_;
    TransferKind transferKind_ = TransferKind::ExportWords;
    bool transferCancelled_ = false;
    std::string transferPath_, transferError_, transferNote_;
    bool transferOk_ = false;
    std::vector<ChromeDictInfo> chromeDicts_;
};

}  // namespace settings
