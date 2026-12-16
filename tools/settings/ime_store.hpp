// Input > IME: autocorrect, the learned-word suggestions, the agy review
// and the personal dictionary — a Qt-free port of the MyShell repo's
// ime/inputmanager.cpp, over the same files, so telemetry-service's
// InputManager and the myshell-autocorrect daemon see every change:
//
//   ~/.config/myshell/input.conf            MYSHELL_AUTOCORRECT_ENABLED (the shell
//                                           starts/stops the daemon on it)
//   $ENCHANT_CONFIG_DIR/en_US.dic, en_GB.dic the personal dictionary (Enchant's lists)
//   <autocorrect dir>/suggestions.tsv       the daemon's queue, read only
//   <autocorrect dir>/decisions.txt         answers, appended here
//   <autocorrect dir>/reviews.tsv           agy's notes on words it left alone
//   <autocorrect dir>/removed-words.txt     removals the browser sync must not undo
//   <autocorrect dir>/dicts/en_med_glut.dic the medical vocabulary, when installed
//
// known() is the duplicate check: a word already in the personal
// dictionary, or one the general dictionary accepts (hunspell en_US/en_GB
// with the vocabulary .dic files, or the corrector's lexicon) is not added
// again — not by hand, and not when agy says "add" (that suggestion is
// rejected instead, silently; agy is not told).
//
// One thread: every call is from the UI thread. agy and the medical
// installer run on worker threads; they signal fd(), and take() applies
// what they produced.
#pragma once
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

    bool autocorrect() const { return autocorrect_; }
    void setAutocorrect(bool on);

    bool sentenceGestures() const { return sentenceGestures_; }
    void setSentenceGestures(bool on);

    bool autoclose() const { return autoclose_; }
    void setAutoclose(bool on);

    const std::vector<std::string> &personal() const { return personal_; }  // sorted, case-insensitive
    // Up to `limit` personal words matching `query` (prefix matches first); `total` all matches.
    std::vector<std::string> search(const std::string &query, size_t limit, size_t &total) const;

    enum class Known { No, Personal, General };
    // `match`: how the personal dictionary spells it (case may differ).
    Known known(const std::string &word, std::string *match = nullptr);
    // Why `raw` can't be added ("" when it can).
    std::string check(const std::string &raw);
    // Adds a word; returns the error, "" on success.
    std::string add(const std::string &raw);
    void remove(const std::string &word);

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
    bool generalAccepts(const std::string &word);
    void signal();

    std::string confPath_, enchantDir_, userDir_, dataDir_;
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
    void *hunLib_ = nullptr, *hunUS_ = nullptr, *hunGB_ = nullptr;
    int (*hunSpell_)(void *, const char *) = nullptr;
    void (*hunDestroy_)(void *) = nullptr;
    std::set<std::string> lexicon_;

    int wakeFd_ = -1;
    std::thread reviewThread_, medicalThread_;
    std::atomic<int> reviewPid_{0}, medicalPid_{0};
    std::atomic<bool> reviewDone_{false}, medicalDone_{false};
    std::vector<std::string> batch_;
    Run reviewRun_, medicalRun_;
    bool medicalTarget_ = false;
    std::string medicalError_;
};

}  // namespace settings
