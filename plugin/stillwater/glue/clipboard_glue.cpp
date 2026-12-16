// The clipboard history's recorder. services/clipboard_history.hpp keeps the file; the widgets
// popout's Clipboard tab shows it. The old Qt shell's ClipboardHistoryModel used to record; with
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
#include "interface.hpp"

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

void Interface::clipboardSelectionChanged(const std::string &appId) {
    // Another account's clipboard is its own (data-control is the primary's alone), and the
    // greeter's is nobody's.
    if (ownerUid() != primaryUid() || greeterMode()) return;
    if (appId.empty() && host.timeMs() < clipSelfUntil_) return;  // our own wl-copy
    if (clipCap_.process) {
        clipAgain_ = true;
        clipAgainApp_ = appId;
        return;
    }
    clipCap_ = {};
    clipCap_.appId = appId;
    clipCap_.stage = 1;
    const std::string types = runtimeBase() + "-types";
    clipCap_.process = host.processSpawn("exec timeout -k 1 " + std::to_string(kListSecs) + " wl-paste --list-types > " + shq(types) +
                                             " 2>/dev/null",
                                         "clip-types");
    if (!clipCap_.process) clipCap_ = {};
}

bool Interface::clipboardProcessExit(ms_handle process, int32_t) {
    if (!process || process != clipCap_.process) return false;
    clipCap_.process = 0;
    const std::string base = runtimeBase();

    if (clipCap_.stage == 1) {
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
            clipCap_.reads = plan.reads;
            clipCap_.stage = 2;
            clipCap_.process = host.processSpawn(cmd, "clip-read");
            if (clipCap_.process) return true;
        }
    } else if (clipCap_.stage == 2) {
        std::vector<svc::clip::Payload> payloads;
        for (size_t i = 0; i < clipCap_.reads.size(); ++i) {
            const auto &r = clipCap_.reads[i];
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
        svc::clip::Entry e = svc::clip::build(payloads, clipCap_.appId);
        if (!e.kind.empty()) {
            svc::clip::History h = svc::clip::load();
            if (svc::clip::insert(h, std::move(e))) svc::clip::save(h);
        }
        ::unlink(incomingImage().c_str());  // still there when it wasn't kept
        skiaWidgetsClipboardOwner();        // an open Clipboard tab shows it now
    }

    clipCap_ = {};
    if (clipAgain_) {
        clipAgain_ = false;
        clipboardSelectionChanged(clipAgainApp_);
    }
    return true;
}

void Interface::clipboardRecord(const std::vector<Host::DndItem> &items, const std::string &source) {
    if (ownerUid() != primaryUid() || greeterMode() || items.empty()) return;
    std::vector<svc::clip::Payload> payloads;
    for (const auto &it : items) payloads.push_back({it.mime, it.data, {}, false});
    svc::clip::Entry e = svc::clip::build(payloads, source);
    if (e.kind.empty()) return;
    svc::clip::History h = svc::clip::load();
    if (svc::clip::insert(h, std::move(e))) svc::clip::save(h);
    skiaWidgetsClipboardOwner();
}

void Interface::clipboardCopy(const std::vector<Host::DndItem> &items, const std::string &source) {
    if (items.empty()) return;
    if (!host.clipboardSet(items)) {
        // A core without clipboard_set: wl-copy offers the first type (its owner event is ours).
        const std::string path = runtimeBase() + "-copy-" + std::to_string(++clipCopySeq_);
        if (std::ofstream out(path, std::ios::binary | std::ios::trunc); out) out << items.front().data;
        clipSelfUntil_ = host.timeMs() + kSelfCopyMs;
        host.processSpawn("wl-copy --type " + shq(items.front().mime) + " < " + shq(path) + "; rm -f " + shq(path), "clip-copy");
    }
    if (!source.empty()) clipboardRecord(items, source);
}

void Interface::clipboardCopyText(const std::string &text, const std::string &source) {
    clipboardCopy({{"text/plain;charset=utf-8", text}, {"text/plain", text}, {"UTF8_STRING", text}}, source);
}

}  // namespace stillwater::iface
