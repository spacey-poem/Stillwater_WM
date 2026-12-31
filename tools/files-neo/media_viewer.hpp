#pragma once

#include "desktop_apps.hpp"
#include "fs_model.hpp"
#include "mpris_service.hpp"
#include "media_info.hpp"
#include "video_surface.hpp"
#include "video/player.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/text_area.hpp"
#include "ui/kit/ui.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/thumbnail.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkRect.h"
#include "include/core/SkRRect.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace files {

struct PdfTocItem {
    std::string title;
    int page = 1;
    int level = 0;
};

namespace kit = stillwater::ui::kit;

class MediaViewer {
public:
    using TrashFn = std::function<void(const std::string &)>;
    using WakeFn = std::function<void()>;
    using SelectionSyncFn = std::function<void(const std::string &)>;

    MediaViewer(stillwater::ui::ThumbnailCache &thumbCache,
                WakeFn wakeFn,
                SelectionSyncFn selSyncFn,
                TrashFn trashFn);
    ~MediaViewer();

    bool isOpen() const { return open_; }
    // Full screen, a video playing and its controls gone: no pointer over it
    bool pointerHidden() const;
    bool covering() const { return (open_ || exiting_) && heroT_ >= 0.999f; }  // the window is fully opaque with the viewer
    bool isVisible() const { return open_ || exiting_; }  // true while sliding out
    bool isFullscreen() const { return fullscreen_; }
    const std::string &currentPath() const { return currentPath_; }
    const std::string &kind() const { return kind_; }

    static std::string detectViewerKind(const std::string &path, const std::string &mime = "");
    static bool isSupported(const std::string &kind) {
        return kind == "image" || kind == "animated" || kind == "video" || kind == "audio" || kind == "pdf" || kind == "text" || kind == "markdown";
    }
    static bool isDocument(const std::string &kind) {
        return kind == "pdf" || kind == "text" || kind == "markdown";
    }

    // gallery: full screen from an item's page: only pictures and videos, the wheel (or a sideways
    // scroll) steps through them, a video starts at startAt and doesn't run on into the next
    void open(const std::string &path,
              const std::vector<FileItem> &allFolderItems,
              const std::vector<std::string> &activeSelection = {},
              bool mediaOnly = false,
              bool gallery = false,
              double startAt = 0.0);
    bool gallery() const { return gallery_; }
    void close();
    void finishClose();

    void step(int dir);
    void firstFile(bool last);
    void toggleFullscreen();
    void openInPip();
    void syncFullscreen(bool fs);
    // Where the file's tile is in the folder view (for the hero transition); false if not on screen.
    void setHeroRectCallback(std::function<bool(const std::string &, kit::Box &)> cb) { heroRectFn_ = std::move(cb); }
    void setFullscreenToggleCallback(std::function<void(bool)> cb) { onFullscreenToggle_ = std::move(cb); }
    void setWindowState(bool maximized, bool focused) { winMaximized_ = maximized; winFocused_ = focused; }
    using IdleInhibitFn = std::function<void(bool)>;
    void setIdleInhibitCallback(IdleInhibitFn fn) { idleInhibitFn_ = std::move(fn); }
    void trashCurrent();

    // Input handlers (returns true if event was consumed)
    bool handleUiEvent(const kit::Event &e);
    bool key(uint32_t sym, uint32_t mods, const std::string &utf8);
    bool pointerMove(double x, double y);
    bool button(uint32_t b, bool down, uint32_t serial);
    bool scroll(double dx, double dy, int value120x, int value120y, uint32_t source, bool stop, bool ctrlHeld);
    void pinchBegin();
    void pinchBeginAt(double x, double y);
    void pinchUpdate(double scale, double dx, double dy);
    void pinchUpdateAt(double x, double y, double scale);
    void pinchEnd(bool cancelled);
    void zoomAt(float x, float y, float newScale);

    // Drawing
    void paint(SkCanvas *canvas, kit::Ui &ui, const stillwater::ui::Theme &theme,
               double scale, int winW, int winH, uint64_t nowMs,
               stillwater::ui::Gpu &gpu);
    void paintContent(SkCanvas *canvas, kit::Ui &ui, const stillwater::ui::Theme &theme,
                      double scale, int winW, int winH, uint64_t nowMs,
                      stillwater::ui::Gpu &gpu);

    // Event polling / mpv drain update
    void update();

    int eventFd() const;

    void wakeChrome();  // the bars, faded out while nothing moves: shown again

private:
    void refreshNeighbors();
    void loadCurrentFile();
    void syncMpris();           // the track/state for the current file (needs mprisRunning_)
    void pollAsync();           // adopt finished background work (decoded image, player, MPRIS)
    void startPrepThread(bool wantPlayer, bool wantMpris);
    void beginVideoLoad();
    void syncMprisOrDefer();
    bool mprisStartQueued_ = false;
    void startOcrAsync();
    void clampPan();

    // PDF support
    void loadPdfInfo(const std::string &path);
    sk_sp<SkImage> getPdfPage(int page);
    void setPdfPage(int page);
    void prefetchPdfNeighborPages();
    void stepPdfFile(int dir);

    // Document (Text / Code / Markdown) support
    void loadDocumentFile(const std::string &path);
    void stepDocFile(int dir);
    void renderMarkdown(SkCanvas *canvas, kit::Ui &ui, const kit::Palette &P, const SkRect &cardRect);
    void renderPlainText(SkCanvas *canvas, kit::Ui &ui, const kit::Palette &P, const SkRect &cardRect);
    void layoutMarkdown(kit::Ui &ui, float availW, float fontSize);

    std::string formatTime(double seconds) const;

    stillwater::ui::ThumbnailCache &thumbCache_;
    WakeFn wakeFn_;
    SelectionSyncFn selSyncFn_;
    TrashFn trashFn_;
    std::function<void(bool)> onFullscreenToggle_;

    bool open_ = false;
    bool exiting_ = false;
    bool heroOpening_ = false;
    bool heroHold_ = false;
    int heroHoldFrames_ = 0;
    uint64_t heroHoldSince_ = 0;
    float heroT_ = 1.0f;
    kit::Box heroSrc_{};
    bool heroSrcValid_ = false;
    std::function<bool(const std::string &, kit::Box &)> heroRectFn_;
    bool fullscreen_ = false;
    bool winMaximized_ = false;
    bool winFocused_ = true;
    bool videoFill_ = false;      // the video covers the stage (cropped) instead of fitting in it
    double videoSpeed_ = 1.0;     // 0.25x .. 4x (kept from video to video)
    bool speedMenuOpen_ = false;  // the speed pill's menu, above it
    // The playing video's tracks (ffprobe on a thread, media::readVideo: its own, then the subtitle
    // files beside it); `path` says which file they are of.
    struct TrackProbe {
        std::mutex mu;
        bool done = false;
        std::string path;
        media::Video v;
    };
    std::shared_ptr<TrackProbe> probe_;
    std::vector<media::Track> subTracks() const;  // its own subtitles, then the files beside it, as mpv numbers them
    std::vector<media::Track> audioTracks() const;
    std::string subSid_ = "auto";  // chosen subtitle ("auto": mpv's pick, "no": off, else an sid)
    int aid_ = 0;                  // chosen sound track (0: mpv's pick)
    int trackMenu_ = 0;            // 1 the subtitles menu, 2 the sound tracks menu (under the toolbar)
    SkRect trackMenuBox_ = SkRect::MakeEmpty(), trackBtnBox_ = SkRect::MakeEmpty();
    SkRect speedMenuBox_ = SkRect::MakeEmpty(), speedPillBox_ = SkRect::MakeEmpty();
    int sideSubs_ = 0;            // subtitle files beside the current video (loaded with it)
    bool subsOn_ = true;          // show subtitles when there are some
    void stepVideo(int dir);      // to the previous / next video in the list, if any
    bool mediaOnly_ = true;
    bool galleryFsSeen_ = false;  // the gallery's full screen was granted: losing it closes the gallery
    bool gallery_ = false;
    std::string startAtPath_;  // the video that starts at startAt_ (once)
    double startAt_ = 0.0;
    float stepAcc_ = 0.0f;     // the gallery's wheel, towards a step

    std::string currentPath_;
    std::string kind_; // "image", "animated", "video", "audio", "other"
    std::vector<std::string> viewSet_;
    std::vector<std::string> playlist_; // playable files in queue (video/audio)
    std::vector<std::string> navList_;  // full list being stepped through
    std::unordered_map<std::string, std::string> navMime_;  // the folder's MIME types: a raw photo is a picture by type, not name
    std::string kindOf(const std::string &path) const {
        auto it = navMime_.find(path);
        return detectViewerKind(path, it == navMime_.end() ? std::string() : it->second);
    }
    int navIndex_ = -1;
    std::string prevPath_;
    std::string nextPath_;

    // Immersive chrome timer (2.5s)
    uint64_t lastPointerMoveMs_ = 0;
    double lastPx_ = 0, lastPy_ = 0;
    double px_ = 0, py_ = 0;
    bool chromeVisible_ = true;

    // Click tracking for double clicks
    uint64_t lastClickMs_ = 0;
    double lastClickPx_ = 0;
    double lastClickPy_ = 0;

    // Image viewer state
    sk_sp<SkImage> loadedImage_;
    std::string loadedImagePath_;
    sk_sp<SkImage> neighborPrevImage_;
    sk_sp<SkImage> neighborNextImage_;
    float scale_ = 1.0f;
    float fitScale_ = 1.0f;
    bool fitted_ = true;
    float panX_ = 0.0f;
    float panY_ = 0.0f;
    int turns_ = 0; // 90-degree clockwise turns
    bool draggingImage_ = false;
    double dragStartX_ = 0, dragStartY_ = 0;
    float dragStartPanX_ = 0, dragStartPanY_ = 0;
    float pinchStartScale_ = 1.0f;
    float pinchStartPanX_ = 0.0f;
    float pinchStartPanY_ = 0.0f;
    float pinchImgX_ = 0.0f;
    float pinchImgY_ = 0.0f;
    float pinchAnchorX_ = 0.0f;
    float pinchAnchorY_ = 0.0f;
    int winW_ = 0, winH_ = 0;

    // OCR tool state
    bool ocrSelecting_ = false;
    bool ocrDragging_ = false;
    SkRect ocrSelectionRect_{};
    bool ocrPanelOpen_ = false;
    std::string ocrRecognizedText_;
    bool ocrInProgress_ = false;
    bool ocrCopied_ = false;
    std::thread ocrThread_;

    // PDF viewer state
    int pdfPageCount_ = 1;
    int pdfCurrentPage_ = 1;
    float pdfPageWidthPts_ = 612.0f;
    float pdfPageHeightPts_ = 792.0f;
    std::vector<PdfTocItem> pdfToc_;
    bool pdfTocOpen_ = false;
    float pdfTocScrollY_ = 0.0f;
    // PDF work runs on threads that hold only this (never the viewer). gen names the document:
    // a result for an older one is dropped, so a page of the last PDF never lands in this one.
    struct PdfShared {
        std::mutex mu;
        std::atomic<uint64_t> gen{0};
        std::unordered_map<int, sk_sp<SkImage>> cache;   // pages of document `gen`
        std::unordered_set<int> inflight;
        bool infoReady = false;                          // pdfinfo / outline of document `gen`
        int pages = 1;
        float pageW = 612.f, pageH = 792.f;
        std::vector<PdfTocItem> toc;
    };
    std::shared_ptr<PdfShared> pdf_ = std::make_shared<PdfShared>();
    uint64_t pdfGen_ = 0;
    int pdfShownPage_ = 0;              // the page loadedImage_ holds (0: none yet)
    std::string pdfCacheDir_;           // per document version: path + mtime + size
    void requestPdfPage(int page);
    void dropPdfCache();
    float pageScrollAcc_ = 0.0f;

    // Video / Audio player
    std::unique_ptr<stillwater::video::Player> player_;
    VideoSurface videoSurface_;
    bool audioOutputMuted_ = false;
    float volume_ = 0.8f; // 0..1
    bool seeking_ = false;
    double hoverSeekFraction_ = -1.0;

    // Background work: the image decode, the mpv instance and the MPRIS bus start must not stall the UI
    struct ImgResult { uint64_t gen = 0; std::string path; sk_sp<SkImage> img, prev, next; };
    struct ImgShared { std::mutex mu; std::shared_ptr<ImgResult> result; };
    std::shared_ptr<ImgShared> imgShared_ = std::make_shared<ImgShared>();
    uint64_t loadGen_ = 0;
    bool contentLoading_ = false;       // the picture/video is not ready yet: the thumbnail stands in
    std::thread prepThread_;
    std::atomic<bool> prepDone_{false};
    bool prepRunning_ = false;
    std::unique_ptr<stillwater::video::Player> pendingPlayer_;
    bool videoPending_ = false;         // a video load waits for the player
    bool mprisDirty_ = false;
    sk_sp<SkImage> placeholderThumb();

    // MPRIS service
    MprisService mpris_;
    bool mprisRunning_ = false;
    MprisCallbacks mprisCallbacks_;
    void ensureMprisStarted();
    void stopMpris();

    // Document (Text / Code / Markdown) state
    std::string docContent_;
    size_t docLineCount_ = 0;
    kit::TextArea docTextArea_;
    bool docMdFormatted_ = true;
    float docScrollY_ = 0.0f;
    float docMaxScrollY_ = 0.0f;
    bool docCopiedToast_ = false;
    uint64_t docCopiedToastMs_ = 0;
    float docFontSize_ = 14.0f;
    bool docDragging_ = false;
    SkRect docCardRect_{};
    SkRect docContentRect_{};
    kit::Ui *lastUi_ = nullptr;

    struct MdBlock {
        enum Type {
            Heading1,
            Heading2,
            Heading3,
            Heading4,
            Paragraph,
            Quote,
            Checkbox,
            Bullet,
            Numbered,
            CodeBlock,
            HorizontalRule
        };
        Type type = Paragraph;
        float relY = 0.0f;
        float height = 0.0f;
        std::string text;
        std::string extra;
        bool checked = false;
        std::vector<std::string> lines;
    };
    void syncInhibitors();
    IdleInhibitFn idleInhibitFn_;
    bool lastScreenSaverInhibited_ = false;
    bool lastSuspendInhibited_ = false;

    std::vector<MdBlock> docMdBlocks_;
    float docMdTotalH_ = 0.0f;
    float docMdLaidW_ = -1.0f;
    float docMdLaidFontSize_ = -1.0f;
};

} // namespace files
