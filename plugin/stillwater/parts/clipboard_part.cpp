// The clipboard history's recorder. services/clipboard_history.hpp keeps the file; the widgets
// popout's Clipboard tab shows it. A part of its own (docs/split-plan.md section 19): it knows the host and nothing of the Interface. The old Qt shell's ClipboardHistoryModel used to record; with
// no shell nothing did, so the tab stayed empty whatever was copied.
//
// A new selection (onClipboardOwner: the core's new_selection, with the focused app as source)
// is read through data-control, never through the focused client:
//   1. wl-paste --list-types                  what it offers
//   2. svc::clip::plan(types)                 what to read (nothing of a password manager's secret)
//   3. wl-paste --type T | head -c CAP        each payload; an image straight into the history folder
//   4. svc::clip::build + insert              first in the history (HTML as Markdown); the popout re-reads
// None of it can hold the clipboard or the compositor up:
//   - every read is a child process under `timeout` (a source that never answers is killed after
//     a few seconds) and capped by `head -c` (huge text is cut, an over-cap image dropped);
//   - one capture at a time; selections that change meanwhile fold into one more capture of the newest;
//   - the recorder never takes the selection over: paste keeps getting what the app offers, in all
//     its types, and the app keeps its clipboard;
//   - long text and HTML live in side files, so history.json stays small to load.
// Copies the plugin makes itself (screenshots, OCR text, the scratchpad, the palette, the control
// popout) go in directly with their source named ("stillwater.<tool>"): the core's clipboard_set
// fires no clipboard_owner, and the owner event of a wl-copy fallback is ignored for a moment.
// Any app can name itself the same way by also offering application/x-stillwater-source.
#include "parts/clipboard_part.hpp"

#include "services/clipboard_history.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {

constexpr int kListSecs = 2;      // wl-paste --list-types
constexpr int kReadSecs = 4;      // each payload
constexpr uint64_t kSelfCopyMs = 3000;

std::string runtimeBase() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/stillwater-clip-" + std::to_string(::getpid());
}

std::string incomingImage() { return svc::clip::dir() + "/incoming-" + std::to_string(::getpid()) + ".part"; }

std::string shq(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

std::string readFile(const std::string &path, size_t max) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string s(max, '\0');
    in.read(s.data(), std::streamsize(max));
    s.resize(size_t(in.gcount()));
    return s;
}

uint64_t fileSize(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? uint64_t(st.st_size) : 0;
}

}  // namespace

void ClipboardPart::selectionChanged(const std::string &appId) {
    if (!may_()) return;
    if (appId.empty() && host_.timeMs() < selfUntil_) return;  // our own wl-copy
    if (capture_.process) {
        again_ = true;
        againApp_ = appId;
        return;
    }
    capture_ = {};
    capture_.appId = appId;
    capture_.stage = 1;
    const std::string types = runtimeBase() + "-types";
    capture_.process = host_.processSpawn("exec timeout -k 1 " + std::to_string(kListSecs) + " wl-paste --list-types > " + shq(types) +
                                             " 2>/dev/null",
                                         "clip-types");
    if (!capture_.process) capture_ = {};
}

bool ClipboardPart::processExit(ms_handle process, int32_t) {
    if (!process || process != capture_.process) return false;
    capture_.process = 0;
    const std::string base = runtimeBase();

    if (capture_.stage == 1) {
        std::vector<std::string> types;
        std::istringstream in(readFile(base + "-types", 64u << 10));
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) types.push_back(line);
        }
        ::unlink((base + "-types").c_str());
        const svc::clip::Plan plan = svc::clip::plan(types);
        if (!plan.skip && !plan.reads.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(svc::clip::dir(), ec);
            std::string cmd;
            for (size_t i = 0; i < plan.reads.size(); ++i) {
                const auto &r = plan.reads[i];
                const std::string out = r.image ? incomingImage() : base + "-" + std::to_string(i);
                // One byte over the cap tells a cut read from one that just fit.
                cmd += "timeout -k 1 " + std::to_string(kReadSecs) + " wl-paste --no-newline --type " + shq(r.mime) +
                       " 2>/dev/null | head -c " + std::to_string(r.cap + 1) + " > " + shq(out) + "; ";
            }
            capture_.reads = plan.reads;
            capture_.stage = 2;
            capture_.process = host_.processSpawn(cmd, "clip-read");
            if (capture_.process) return true;
        }
    } else if (capture_.stage == 2) {
        std::vector<svc::clip::Payload> payloads;
        for (size_t i = 0; i < capture_.reads.size(); ++i) {
            const auto &r = capture_.reads[i];
            svc::clip::Payload p;
            p.mime = r.mime;
            if (r.image) {
                p.file = incomingImage();
                p.truncated = fileSize(p.file) > r.cap;
            } else {
                const std::string path = base + "-" + std::to_string(i);
                p.data = readFile(path, r.cap + 1);
                ::unlink(path.c_str());
                if (p.data.size() > r.cap) p.data.resize(r.cap), p.truncated = true;
            }
            payloads.push_back(std::move(p));
        }
        svc::clip::Entry e = svc::clip::build(payloads, capture_.appId);
        if (!e.kind.empty()) {
            svc::clip::History h = svc::clip::load();
            if (svc::clip::insert(h, std::move(e))) svc::clip::save(h);
        }
        ::unlink(incomingImage().c_str());  // still there when it wasn't kept
        changed_();
    }

    capture_ = {};
    if (again_) {
        again_ = false;
        selectionChanged(againApp_);
    }
    return true;
}

void ClipboardPart::record(const std::vector<Host::DndItem> &items, const std::string &source) {
    if (items.empty() || !may_()) return;
    std::vector<svc::clip::Payload> payloads;
    for (const auto &it : items) payloads.push_back({it.mime, it.data, {}, false});
    svc::clip::Entry e = svc::clip::build(payloads, source);
    if (e.kind.empty()) return;
    svc::clip::History h = svc::clip::load();
    if (svc::clip::insert(h, std::move(e))) svc::clip::save(h);
    changed_();
}

void ClipboardPart::copy(const std::vector<Host::DndItem> &items, const std::string &source) {
    if (items.empty()) return;
    if (host_.canClipboardSet()) {
        host_.clipboardSet(items);
    } else {
        // A core without clipboard_set: wl-copy offers the first type (its owner event is ours).
        const std::string path = runtimeBase() + "-copy-" + std::to_string(++copySeq_);
        if (std::ofstream out(path, std::ios::binary | std::ios::trunc); out) out << items.front().data;
        selfUntil_ = host_.timeMs() + kSelfCopyMs;
        host_.processSpawn("wl-copy --type " + shq(items.front().mime) + " < " + shq(path) + "; rm -f " + shq(path), "clip-copy");
    }
    if (!source.empty()) record(items, source);
}

void ClipboardPart::copyText(const std::string &text, const std::string &source) {
    copy({{"text/plain;charset=utf-8", text}, {"text/plain", text}, {"UTF8_STRING", text}}, source);
}

}  // namespace stillwater::iface
