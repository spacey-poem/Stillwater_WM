// The clipboard history's recorder and our own copies, as a part of its own (docs/split-plan.md section 19): the first that
// needs only the host and two functions, so the first that can move to sw-services.
#ifndef STILLWATER_PARTS_CLIPBOARD_PART_HPP
#define STILLWATER_PARTS_CLIPBOARD_PART_HPP

#include "services/clipboard_history.hpp"
#include "stillwater/plugin.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stillwater::iface {

class ClipboardPart {
public:
    // may: whether this account's clipboard is ours to record now. changed: the history has a new entry.
    ClipboardPart(Host &host, std::function<bool()> may, std::function<void()> changed)
        : host_(host), may_(std::move(may)), changed_(std::move(changed)) {}
    ClipboardPart(const ClipboardPart &) = delete;
    ClipboardPart &operator=(const ClipboardPart &) = delete;

    // A client set the clipboard (`appId` its source, "" unknown): read it through data-control
    // (time-boxed, size-capped child processes) into the history.
    void selectionChanged(const std::string &appId);
    // A child process ended: false if it wasn't one of ours.
    bool processExit(ms_handle process, int32_t status);
    // Puts `items` on the clipboard (the core's selection; wl-copy of the first if the core can't)
    // and, with `source` set ("stillwater.screenshot", ...), records them under that source.
    void copy(const std::vector<Host::DndItem> &items, const std::string &source);
    void copyText(const std::string &text, const std::string &source);
    void record(const std::vector<Host::DndItem> &items, const std::string &source);

private:
    struct Capture {
        ms_handle process = 0;
        int stage = 0;  // 1 listing the types, 2 reading the payloads
        std::string appId;
        std::vector<svc::clip::Read> reads;
    };
    Host &host_;
    std::function<bool()> may_;
    std::function<void()> changed_;
    Capture capture_;
    bool again_ = false;  // the selection changed during a capture
    std::string againApp_;
    uint64_t selfUntil_ = 0;  // a wl-copy of ours: its owner event isn't recorded
    uint64_t copySeq_ = 0;
};

}  // namespace stillwater::iface

#endif
