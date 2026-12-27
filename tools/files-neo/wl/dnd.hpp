#pragma once
#include "wl/display.hpp"
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace files::wl {

// Drag and drop of files (text/uri-list) over wl_data_device: our own drags out of the window, and
// drags from anywhere (this window's included) coming in.
class Dnd {
public:
    static constexpr uint32_t kCopy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    static constexpr uint32_t kMove = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;

    explicit Dnd(Display &);
    ~Dnd();
    Dnd(const Dnd &) = delete;

    // Incoming drag over the window (positions in surface coordinates)
    std::function<void(double, double)> enter;
    // 0: nothing to drop here; otherwise the action to prefer (kCopy / kMove)
    std::function<uint32_t(double, double)> motion;
    std::function<void()> leave;
    // false: refused, the drag ends as cancelled (the source keeps its files)
    std::function<bool(double, double, std::vector<std::string>, uint32_t action)> drop;
    // Our drag finished (dropped somewhere or cancelled)
    std::function<void()> sourceEnded;

    // Start dragging `paths`; `argb` (premultiplied, w x h pixels at `bufScale`) is the icon under the pointer
    bool start(const std::vector<std::string> &paths, uint32_t serial, const std::vector<uint32_t> &argb,
               int w, int h, int bufScale, int hotX, int hotY);
    bool dragging() const { return source_ != nullptr; }
    bool available() const { return device_ != nullptr; }

    // ── The clipboard (the seat's selection) ──
    // Puts files on it, as GNOME's and KDE's file managers read them (x-special/gnome-copied-
    // files, application/x-kde-cutselection, text/uri-list) and as text (their paths).
    // serial: the input event that asked (Input::serial()).
    void setClipboard(const std::vector<std::string> &paths, bool cut, uint32_t serial);
    // Empties it if it holds our files (a cut is used up by its paste).
    void clearClipboard(uint32_t serial);
    // Files are on it (ours, or another app's offer has a file type). Reads nothing.
    bool clipboardHasFiles() const;
    // The files on it, *cut when they were cut. Another app's are read from its offer (a
    // round trip; up to 1.5 s if that app is slow to answer).
    std::vector<std::string> clipboardFiles(bool *cut);

private:
    struct Offer {
        Dnd *self = nullptr;
        wl_data_offer *offer = nullptr;
        std::vector<std::string> mimes;
        uint32_t action = 0;
        bool uris() const;
    };
    void destroyOffer(Offer *o);
    void endSource();
    std::vector<std::string> readUris(Offer &o);
    std::string readOffer(Offer &o, const char *mime);
    Offer *selection_ = nullptr;           // the clipboard's offer (another app's, or ours echoed back)
    wl_data_source *selSource_ = nullptr;  // our clipboard, while we hold it
    std::vector<std::string> selPaths_;
    bool selCut_ = false;

    Display &wl_;
    wl_data_device *device_ = nullptr;
    std::unordered_map<wl_data_offer *, std::unique_ptr<Offer>> offers_;
    Offer *cur_ = nullptr;
    uint32_t serial_ = 0, lastAction_ = 0xffffffffu;
    wl_data_source *source_ = nullptr;
    std::vector<std::string> sourcePaths_;
    wl_surface *icon_ = nullptr;
    wl_buffer *iconBuffer_ = nullptr;
};

}  // namespace files::wl
