// The screenshot editor drawn by the plugin with Skia: the shell's
// ScreenshotEditor.qml / components/ImageEditorView.qml, full screen over
// everything, opened with a capture (ui/screenshot_glue.cpp takes it: a
// window through surface_capture, the screen through output_capture).
//
//   stage    the capture fitted and centred (never past 1:1 device pixels),
//            the annotations over it, the crop's dimming, frame, handles and
//            size readout
//   toolbar  Crop, Pen, Highlighter, Rectangle, Arrow, Text (text size - and
//            + while it is the tool), six colours, Undo, Extract text, Copy,
//            Save, Close
//   zoom     beside the toolbar: out, the size (100% is 1:1 device pixels), in, fit
//   ocr      the extracted text in a panel at the right, Copy text, Hide
//   toast    what Save or Copy did
//
// It opens in the crop tool with the whole image cropped. Keys (as the QML's
// Shortcuts): Esc closes, Enter copies and closes, Ctrl+C copies, Ctrl+S
// saves, Ctrl+Z undoes, C P H R A X pick a tool, T extracts text. The text
// tool places a label where it is clicked (Enter commits, Shift+Enter breaks
// the line, Esc drops it); a click on a label edits it again, a drag moves it.
//
// Zoom: Ctrl+wheel at the pointer, + and -, 0 fits (again: a tall or wide picture whole), 1 is 1:1.
// The wheel scrolls what is larger than the stage (Shift: sideways), the middle button drags it, and
// a crop, a rectangle or an arrow dragged past the stage's edge scrolls on.
//
// Crop and annotations are kept in image pixels; the preview and the file
// are drawn by the same painter (shell_ui/capture/shot_render.hpp). Save, copy and text
// recognition are the glue's (files, wl-copy, tesseract): the editor hands
// it the part wanted and what was drawn on it (ShotAction) and shows what came back (toast(),
// ocrDone()).
//
// Not here: pointer cursor shapes (the core has no call for them), a
// selection in a label being typed.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/text_area.hpp"
#include "ui/kit/ui.hpp"
#include "shell_ui/capture/shot_render.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct ShotConfig {
    Theme theme;
    int32_t x = 0, y = 0, w = 0, h = 0;  // the output (logical px): the canvas covers it
    double scale = 1.0;
    float z = 3.0f;
    float radius = 18.0f;                // Theme.windowRadius
    bool operator==(const ShotConfig &) const = default;
};

// What it asks of the glue.
//   stop      (busy) end the scroll capture now, keeping what it has
//   save      write `image` (the crop with the annotations) under Pictures/Screenshots
//   copy      `image` to the clipboard (close: then close, Enter's copy-and-close)
//   copytext  `text` to the clipboard
//   ocr       recognize `image` (prepared) with tesseract's page segmentation `psm`
//   closed    it closed: the capture can go
struct ShotAction {
    std::string verb;
    SkIRect crop = SkIRect::MakeEmpty();   // save, copy, ocr: the part wanted, in the picture's px
    sk_sp<SkImage> layer{};                // save, copy: what was drawn on it (null: nothing),
    SkIRect layerAt = SkIRect::MakeEmpty();  // and where
    double scale = 1;                      // ocr: the picture's px per logical px
    std::string text{};
    bool close = false;
};

class ScreenshotEditor {
public:
    ScreenshotEditor(const Host &host, Gpu &gpu);
    ~ScreenshotEditor();
    void setHandler(std::function<void(const ShotAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    bool typing() const { return draft_.has_value(); }  // a label
    // A capture: `image` premultiplied, `scale` its pixels per logical px.
    void open(sk_sp<SkImage> image, double scale);
    // A scroll capture's picture as it grows: open with the tools off (only Stop and Close), the
    // picture replaced as rows come (the view follows its end), `ready` turns the tools on.
    void openBusy(sk_sp<SkImage> image, double scale, const std::string &status);
    void setImage(sk_sp<SkImage> image);
    void setStatus(const std::string &status);
    void ready(const std::string &message);
    bool busy() const { return open_ && busy_; }
    void close();
    void update(const ShotConfig &cfg);

    // The glue's answers.
    void toast(const std::string &msg);
    void ocrDone(const std::string &text, const std::string &error);

    void pointer(double x, double y);
    // True when the press or release is its own (while open: every one).
    bool button(uint32_t button, bool pressed);
    bool axis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source);
    bool pinch(uint32_t phase, double scale, double dx, double dy);
    bool key(uint32_t sym, uint32_t mods);
    void keyUp(uint32_t sym);
    bool timer(ms_handle t);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

    // For tests (msg plugin shot ...).
    void setCrop(int x, int y, int w, int h);
    void addAnnotation(const shot::Annotation &a);
    void save();
    void copy(bool closeAfter);
    void runOcr();
    std::string describe() const;

private:
    enum class Tool { Crop, Pen, Highlighter, Rect, Arrow, Text };
    enum class Drag { None, CropNew, CropMove, CropResize, Stroke, TextPress, Pan };
    struct Layout {
        kit::Box stage;   // where the image may go
        kit::Box image;   // the image as drawn
        float vs = 1;     // view px per image px
        float fit = 1, whole = 1, one = 1;  // vs fitted as it opens; all of it in view; 1:1 device px
        float maxScroll = 0;  // a picture taller than the stage scrolls
        float maxScrollX = 0; // one wider than it, sideways
        kit::Box ocr;     // the text panel (w 0: hidden)
        kit::Box toolbar;
        kit::Box zoomBar;
    };
    Layout layout() const;
    SkIRect cropRect() const;
    bool cropIsFull() const;
    SkPoint toImage(float vx, float vy, const Layout &l) const;
    // The zoom, `z` view px per image px, what is at (ax, ay) staying there. `stops`: passing the fitted
    // size or 1:1 on the way stops there.
    void zoomTo(float z, float ax, float ay, bool stops);
    void zoomStep(float notches);  // about the stage's middle
    void zoomFit();
    bool scrollView(float dx, float dy);  // whether it moved
    // How far past the stage's edge a drag is (0: not, or it's one that doesn't scroll).
    SkPoint dragPast(const Layout &l) const;
    void setTool(Tool t);
    void setColor(SkColor c);
    void setTextSize(int i);
    void undo();
    void send(ShotAction a);
    void damageAll();
    void destroyNode();

    // Text labels.
    sk_sp<SkTypeface> face();
    int textAt(SkPoint p) const;
    void beginText(SkPoint p);
    void editText(int index);
    void commitText();
    void cancelText();

    // Crop dragging.
    struct Edges {
        bool l = false, r = false, t = false, b = false;
        bool any() const { return l || r || t || b; }
    };
    Drag hitCrop(float vx, float vy, const Layout &l, Edges &e) const;
    void setCropFrom(SkPoint a, SkPoint b);

    void onEvent(const kit::Event &e);
    bool handleKey(uint32_t sym, uint32_t mods);
    void repeatStart(uint32_t sym, uint32_t mods);
    void repeatStop();
    void draw();
    void drawStage(const Layout &l);
    void drawPicture(const Layout &l);
    void drawCrop(const Layout &l);
    void drawToolbar(const Layout &l);
    void drawZoomBar(const Layout &l);
    void drawOcr(const Layout &l);

    const Host &host_;
    Gpu &gpu_;
    ShotConfig cfg_;
    kit::Ui ui_;
    std::function<void(const ShotAction &)> handler_;
    ms_handle canvas_ = 0, closeTimer_ = 0, toastTimer_ = 0, blinkTimer_ = 0, repeatTimer_ = 0, scrollTimer_ = 0;
    bool open_ = false, closing_ = false;
    double px_ = -1e4, py_ = -1e4;  // the pointer on the screen

    sk_sp<SkImage> image_;
    bool busy_ = false;
    std::string status_;
    float zoom_ = 0;       // view px per image px (0: fitted)
    bool ctrl_ = false, shift_ = false;  // held (the wheel comes without the modifiers)
    float scroll_ = 0;     // a tall picture's view, from its top (view px)
    float scrollX_ = 0;    // a wide one's, from its left
    bool follow_ = true;   // busy: the view stays at the picture's end
    double imgScale_ = 1;
    int imgW_ = 0, imgH_ = 0;
    float cropX_ = 0, cropY_ = 0, cropW_ = 0, cropH_ = 0;
    Tool tool_ = Tool::Crop;
    SkColor color_;
    int textSizeIndex_ = 1;
    std::vector<shot::Annotation> annotations_;
    std::optional<shot::Annotation> pending_;  // the stroke being drawn

    // The label being typed (its text in edit_ until committed), and the one it replaced.
    std::optional<shot::Annotation> draft_;
    kit::LineEdit edit_;
    std::optional<shot::Annotation> draftOriginal_;
    int draftOriginalIndex_ = -1;

    // The press.
    Drag drag_ = Drag::None;
    uint32_t dragButton_ = 0;
    Edges edges_;
    SkPoint panFrom_{0, 0}, panScroll_{0, 0};
    SkPoint press_{0, 0};
    SkRect startCrop_ = SkRect::MakeEmpty();
    int textIndex_ = -1;  // the label under a text press (-2: the press committed the draft)
    SkPoint textStart_{0, 0};
    bool textMoved_ = false;

    // The pinch.
    bool pinching_ = false;
    float pinchStartZoom_ = 1.f;
    float pinchImgX_ = 0.f, pinchImgY_ = 0.f;
    float pinchAnchorX_ = 0.f, pinchAnchorY_ = 0.f;

    // Text recognition.
    bool ocrOpen_ = false, ocrBusy_ = false, ocrFocused_ = false;
    std::string ocrError_;
    kit::TextArea ocrText_;

    std::string toast_;
    bool toastShown_ = false;

    uint32_t repeatSym_ = 0, repeatMods_ = 0;
    bool repeating_ = false;
};

}  // namespace stillwater::ui
