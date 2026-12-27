// A document's item page (page.cpp draws other files, folder_page.cpp folders):
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │ [Find in the document] ˄ ˅ 3 of 12   ⛶│  │ ▣ PDF DOCUMENT        │
//   │┌──┐ ┌──────────────────────────────┐ │  │   Quarterly report.pdf│
//   ││▤ │ │                              │ │  │ [Open] [Open with] …  │
//   ││▤ │ │   the document itself:       │ │  ├──────────────────────┤
//   ││▤ │ │   PDF pages, text, Markdown, │ │  │ About  14 pages …     │
//   ││  │ │   an Office file's pages     │ │  │ Properties (editable) │
//   │└──┘ └──────────────────────────────┘ │  │ Tags and a note       │
//   └──────────────────────────────────────┘  │ Where it came from    │
//                                             │ Related               │
//
// Wide, the preview stays put and the panel scrolls (the page's scroll); narrow, the panel goes
// under the preview and both scroll. The preview scrolls on its own under the pointer.
// What's read (doc_info.hpp) and every page picture (pdftoppm) come off the window's thread.
// An Office file's pages are a PDF LibreOffice makes (headless, cached by file and date);
// without LibreOffice a .docx/.odt shows its text, which we read ourselves.
#include "app.hpp"
#include "spawn.hpp"
#include "tracker_index.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkImage.h"
#include "include/core/SkRRect.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;
namespace fs = std::filesystem;

std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);  // page.cpp

namespace {
enum DocRowStyle { RowMono, RowBody, RowH1, RowH2, RowH3, RowBullet, RowQuote, RowCode, RowRule, RowNote, RowTable };
constexpr float kToolbarH = 52.f;
constexpr float kMonoSize = 13.f, kMonoLineH = 19.f;
constexpr int kMaxLines = 20000;

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string thousands(int64_t n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > (s[0] == '-' ? 1 : 0); i -= 3) s.insert(size_t(i), ",");
    return s;
}

// The UTF-8 code points of s, as byte offsets (and the end)
std::vector<size_t> codepoints(const std::string &s) {
    std::vector<size_t> at;
    for (size_t i = 0; i < s.size(); ++i)
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) at.push_back(i);
    at.push_back(s.size());
    return at;
}

// Markdown's inline marks gone: **bold**, __bold__, `code`, [text](url), ![alt](url)
std::string mdInline(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if ((c == '*' || c == '_') && i + 1 < s.size() && s[i + 1] == c) { ++i; continue; }
        if (c == '`') continue;
        if ((c == '[' || (c == '!' && i + 1 < s.size() && s[i + 1] == '[')) ) {
            const size_t open = c == '!' ? i + 1 : i;
            const size_t close = s.find("](", open);
            const size_t end = close == std::string::npos ? std::string::npos : s.find(')', close);
            if (close != std::string::npos && end != std::string::npos && s.find('\n', open) > end) {
                out += s.substr(open + 1, close - open - 1);
                i = end;
                continue;
            }
        }
        out += c;
    }
    return out;
}

std::string hostOf(const std::string &url) {
    size_t a = url.find("://");
    a = a == std::string::npos ? 0 : a + 3;
    const size_t b = url.find_first_of("/?#", a);
    std::string h = url.substr(a, b == std::string::npos ? std::string::npos : b - a);
    if (const size_t at = h.rfind('@'); at != std::string::npos) h = h.substr(at + 1);
    return h;
}

Rgba tagColor(const Palette &P, const std::string &t) {
    size_t h = std::hash<std::string>{}(lower(t));
    return P.chartSeries[h % 4];
}

std::string runtimeDir() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    const char *home = std::getenv("HOME");
    return rt && *rt == '/' ? std::string(rt) : std::string(home ? home : "/tmp") + "/.cache";
}

std::string cacheDir() {
    const char *c = std::getenv("XDG_CACHE_HOME");
    const char *home = std::getenv("HOME");
    return c && *c == '/' ? std::string(c) : std::string(home ? home : "/tmp") + "/.cache";
}

std::string officeApp() {
    std::string s = findExecutable("soffice");
    if (s.empty()) s = findExecutable("libreoffice");
    return s;
}

struct Mono {
    SkFont font;
    float cellW = 8.f, ascent = 12.f;
};
Mono monoFont(Ui &ui) {
    Mono m;
    m.font = SkFont(ui.gpu().face("monospace", SkFontStyle::Normal()), kMonoSize);
    m.font.setSubpixel(true);
    m.cellW = std::max(4.f, m.font.measureText("M", 1, SkTextEncoding::kUTF8));
    SkFontMetrics fm{};
    m.font.getMetrics(&fm);
    m.ascent = -fm.fAscent + std::floor((kMonoLineH - (fm.fDescent - fm.fAscent)) / 2.f);
    return m;
}
}  // namespace

// ── Which files ──

doc::Kind App::pageDocKind(const FileItem &f) const {
    if (f.isDir || f.path.empty() || f.path[0] != '/' || inArchive() || inTrashView()) return doc::Kind::None;
    return doc::kindOf(f.path, MediaViewer::detectViewerKind(f.path, f.mime));
}

// ── Reading, off the window's thread ──

void App::requestDoc(const FileItem &f, doc::Kind kind) {
    struct stat st{};
    std::string key = f.path;
    if (::stat(f.path.c_str(), &st) == 0)
        key += "\n" + std::to_string(st.st_ino) + "\n" + std::to_string(st.st_ctim.tv_sec) + "." + std::to_string(st.st_ctim.tv_nsec) +
               "\n" + std::to_string(st.st_size);
    if (page_.doc) {
        std::lock_guard lk(page_.doc->mu);
        if (page_.doc->key == key) return;
    }
    if (page_.doc) page_.doc->cancel = true;
    auto box = std::make_shared<ItemPage::DocBox>();
    box->key = key;
    box->path = f.path;
    box->kind = kind;
    // A new read of the same file (saved, changed elsewhere) keeps what's on screen until it's in
    if (page_.doc && page_.doc->path == f.path) {
        std::lock_guard lk(page_.doc->mu);
        box->info = page_.doc->info;
        box->have = page_.doc->have;
        box->lines = page_.doc->lines;
        box->pdf = page_.doc->pdf;
        box->pages = page_.doc->pages;
        box->pageW = page_.doc->pageW;
        box->pageH = page_.doc->pageH;
        box->images = page_.doc->images;
    }
    page_.doc = box;
    const std::string lo = kind == doc::Kind::Office ? officeApp() : std::string();
    if (!lo.empty()) box->converting = true;
    std::thread([box, kind, lo, path = f.path, wake = wakeFn()] {
        doc::Info info = doc::read(path, kind);
        std::vector<std::string> lines;
        bool cut = false;
        if (kind == doc::Kind::Text || kind == doc::Kind::Markdown) {
            std::ifstream in(path, std::ios::binary);
            std::string line;
            size_t bytes = 0;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                bytes += line.size() + 1;
                lines.push_back(std::move(line));
                if (lines.size() >= size_t(kMaxLines) || bytes > (4u << 20)) { cut = !in.eof() && in.peek() != EOF; break; }
            }
        }
        {
            std::lock_guard lk(box->mu);
            if (box->cancel) return;
            box->info = std::move(info);
            box->have = true;
            box->lines = std::move(lines);
            box->linesCut = cut;
            box->gen = 1;
            if (kind == doc::Kind::Pdf) {
                box->pdf = path;
                box->pages = box->info.pages;
                if (box->info.pageW > 0) { box->pageW = box->info.pageW; box->pageH = box->info.pageH; }
            }
        }
        wake();
        if (lo.empty()) return;
        // An Office file's pages: a PDF from LibreOffice, kept by file and date
        struct stat st{};
        ::stat(path.c_str(), &st);
        const std::string tag = std::to_string(std::hash<std::string>{}(path + "|" + std::to_string(st.st_mtim.tv_sec) + "|" + std::to_string(st.st_size)));
        const std::string dir = cacheDir() + "/stillwater/doc-pdf/" + tag;
        const std::string pdf = dir + "/doc.pdf";
        std::error_code ec;
        std::string err;
        if (!fs::exists(pdf, ec)) {
            fs::create_directories(dir, ec);
            // Its own profile, so a LibreOffice the person has open doesn't take the job (and keep it)
            const std::string profile = "file://" + runtimeDir() + "/stillwater-lo-profile";
            std::vector<std::string> argv = {lo, "--headless", "--norestore", "--nolockcheck", "-env:UserInstallation=" + profile,
                                             "--convert-to", "pdf", "--outdir", dir, path};
            if (const std::string to = findExecutable("timeout"); !to.empty()) argv.insert(argv.begin(), {to, "120"});
            runWait(argv);
            const std::string made = dir + "/" + fs::path(path).stem().string() + ".pdf";
            fs::rename(made, pdf, ec);
            if (ec || !fs::exists(pdf, ec)) err = "LibreOffice couldn’t make its pages.";
        }
        doc::Info pi;
        if (err.empty()) pi = doc::read(pdf, doc::Kind::Pdf);
        std::lock_guard lk(box->mu);
        if (box->cancel) return;
        box->converting = false;
        box->convertErr = err;
        if (err.empty()) {
            box->pdf = pdf;
            box->pages = pi.pages;
            if (pi.pageW > 0) { box->pageW = pi.pageW; box->pageH = pi.pageH; }
        }
        wake();
    }).detach();
}

// A page's picture at px wide: queued for the one renderer (pdftoppm), the newest first
void App::docWantPage(int page, int px) {
    auto box = page_.doc;
    if (!box) return;
    {
        std::lock_guard lk(box->mu);
        if (box->pdf.empty() || page < 1 || page > box->pages) return;
        const auto k = std::make_pair(page, px);
        if (box->images.count(k) || box->asked.count(k)) return;
        box->asked.insert(k);
        box->queue.push_front(k);
        if (box->queue.size() > 16) { box->asked.erase(box->queue.back()); box->queue.pop_back(); }
        if (px > 200) box->lastPage = page;
        if (box->rendering) return;
        box->rendering = true;
    }
    std::thread([box, wake = wakeFn()] {
        const std::string dir = runtimeDir() + "/stillwater-doc-pages";
        std::error_code ec;
        fs::create_directories(dir, ec);
        ::chmod(dir.c_str(), 0700);
        for (;;) {
            std::pair<int, int> job;
            std::string pdf;
            {
                std::lock_guard lk(box->mu);
                if (box->cancel || box->queue.empty()) { box->rendering = false; return; }
                job = box->queue.front();
                box->queue.pop_front();
                pdf = box->pdf;
            }
            const std::string prefix = dir + "/" + std::to_string(::getpid()) + "-" + std::to_string(uintptr_t(box.get())) + "-" +
                                       std::to_string(job.first) + "-" + std::to_string(job.second);
            runWait({"pdftoppm", "-png", "-f", std::to_string(job.first), "-l", std::to_string(job.first), "-scale-to-x",
                     std::to_string(job.second), "-scale-to-y", "-1", "-singlefile", pdf, prefix});
            sk_sp<SkImage> img;
            if (auto data = SkData::MakeFromFileName((prefix + ".png").c_str()))
                if (auto lazy = SkImages::DeferredFromEncodedData(data)) img = lazy->makeRasterImage();
            ::unlink((prefix + ".png").c_str());
            {
                std::lock_guard lk(box->mu);
                if (img) {
                    box->images[job] = img;
                    // Kept: about 30 pictures, those far from the page being read go first
                    while (box->images.size() > 30) {
                        auto far = box->images.begin();
                        for (auto it = box->images.begin(); it != box->images.end(); ++it)
                            if (std::abs(it->first.first - box->lastPage) > std::abs(far->first.first - box->lastPage)) far = it;
                        box->asked.erase(far->first);
                        box->images.erase(far);
                    }
                }
            }
            wake();
        }
    }).detach();
}

// ── The preview's lines ──

void App::docLayoutRows(float w) {
    auto &du = page_.docUi;
    auto box = page_.doc;
    if (!box) return;
    std::lock_guard lk(box->mu);
    const bool md = box->kind == doc::Kind::Markdown && !du.mdRaw;
    const bool office = box->kind == doc::Kind::Office;
    const bool mono = box->kind == doc::Kind::Text || (box->kind == doc::Kind::Markdown && du.mdRaw);
    const std::string key = box->key + "|" + std::to_string(int(w)) + "|" + (md ? "md" : office ? "office" : "mono") +
                            "|" + std::to_string(box->lines.size()) + "|" + std::to_string(box->info.paras.size());
    if (key == du.rowsKey) return;
    du.rowsKey = key;
    du.rows.clear();
    du.matches.clear();
    du.findFor = "\x01";  // the matches again, for the new rows
    float y = 0.f;
    auto push = [&](int style, std::string text, float h, int num = 0, std::string mark = {}) {
        ItemPage::DocUi::Row r;
        r.style = style;
        r.text = std::move(text);
        r.mark = std::move(mark);
        r.num = num;
        r.y = y;
        r.h = h;
        y += h;
        du.rows.push_back(std::move(r));
    };
    if (mono) {
        const Mono m = monoFont(ui_);
        const float gutter = 16.f + m.cellW * float(std::to_string(box->lines.size()).size());
        const size_t cols = size_t(std::max(20.f, (w - gutter - 28.f) / m.cellW));
        int n = 0;
        for (const auto &raw : box->lines) {
            ++n;
            std::string line;
            for (char c : raw) {
                if (c == '\t') line.append(4, ' ');
                else line += c;
            }
            const auto cps = codepoints(line);
            const size_t count = cps.size() - 1;
            if (count <= cols) { push(RowMono, line, kMonoLineH, n); continue; }
            for (size_t a = 0; a < count; a += cols) {
                const size_t b = std::min(count, a + cols);
                push(RowMono, line.substr(cps[a], cps[b] - cps[a]), kMonoLineH, a == 0 ? n : 0);
            }
        }
        if (box->linesCut) push(RowNote, "The first " + thousands(int64_t(box->lines.size())) + " lines. Open it to see the rest.", 34.f);
        du.rowsH = y;
        return;
    }
    const float tw = w - 56.f;
    auto para = [&](int style, const std::string &text, const std::string &mark = {}) {
        const Font f = style == RowH1 ? type::headlineSmall.bold(600) : style == RowH2 ? type::titleLarge.bold(600)
                     : style == RowH3 ? type::titleMedium : type::bodyLarge;
        const float lh = style == RowH1 ? 32.f : style == RowH2 ? 28.f : style == RowH3 ? 24.f : 24.f;
        const float indent = (style == RowBullet || style == RowQuote) ? 26.f : 0.f;
        if (style == RowH1 || style == RowH2) y += 14.f;
        else if (style == RowH3) y += 8.f;
        const auto ls = pageWrapText(ui_, text, f, tw - indent, 400);
        for (size_t i = 0; i < ls.size(); ++i) push(style, ls[i], lh, 0, i == 0 ? mark : std::string());
        y += style == RowBullet ? 4.f : 10.f;
    };
    if (office) {
        if (!box->converting && box->pdf.empty() && !box->info.paras.empty())
            push(RowNote, officeApp().empty() ? "Text only: LibreOffice would show the pages as they print." : "Text only: LibreOffice couldn’t make its pages.", 44.f);
        for (const auto &p : box->info.paras)
            para(p.level == 1 ? RowH1 : p.level == 2 ? RowH2 : p.level == 3 ? RowH3 : p.level < 0 ? RowBullet : RowBody, p.text,
                 p.level < 0 ? "•" : "");
        du.rowsH = y + 16.f;
        return;
    }
    // Markdown, formatted: its front matter is in the panel, not here
    size_t i = 0;
    const auto &L = box->lines;
    if (!L.empty() && (L[0] == "---" || L[0] == "\xEF\xBB\xBF---")) {
        for (size_t k = 1; k < L.size(); ++k)
            if (L[k] == "---" || L[k] == "...") { i = k + 1; break; }
    }
    auto isBlockStart = [](const std::string &l) {
        return l.empty() || l[0] == '#' || l.rfind("```", 0) == 0 || l.rfind("~~~", 0) == 0 || l[0] == '>' || l[0] == '|' ||
               l.rfind("- ", 0) == 0 || l.rfind("* ", 0) == 0 || l.rfind("+ ", 0) == 0 || l == "---" || l == "***" || l == "___";
    };
    auto numbered = [](const std::string &l, size_t *dot) {
        size_t d = 0;
        while (d < l.size() && d < 4 && std::isdigit(static_cast<unsigned char>(l[d]))) ++d;
        if (d == 0 || d + 1 >= l.size() || (l[d] != '.' && l[d] != ')') || l[d + 1] != ' ') return false;
        *dot = d;
        return true;
    };
    const Mono m = monoFont(ui_);
    const size_t codeCols = size_t(std::max(20.f, (tw - 24.f) / m.cellW));
    for (; i < L.size(); ++i) {
        std::string l = L[i];
        const size_t lead = l.find_first_not_of(' ');
        if (lead == std::string::npos) { y += 4.f; continue; }
        const std::string t = l.substr(std::min(lead, size_t(3)) == lead ? lead : 0);
        size_t dot = 0;
        if (t.rfind("```", 0) == 0 || t.rfind("~~~", 0) == 0) {
            const std::string fence = t.substr(0, 3);
            y += 6.f;
            for (++i; i < L.size() && L[i].rfind(fence, 0) != 0; ++i) {
                std::string c;
                for (char ch : L[i]) { if (ch == '\t') c.append(4, ' '); else c += ch; }
                const auto cps = codepoints(c);
                const size_t count = cps.size() - 1;
                if (count == 0) push(RowCode, "", kMonoLineH);
                for (size_t a = 0; a < count; a += codeCols) {
                    const size_t b = std::min(count, a + codeCols);
                    push(RowCode, c.substr(cps[a], cps[b] - cps[a]), kMonoLineH);
                }
            }
            y += 12.f;
        } else if (t[0] == '#') {
            size_t h = 0;
            while (h < t.size() && t[h] == '#') ++h;
            if (h <= 6 && h < t.size() && t[h] == ' ') para(h == 1 ? RowH1 : h == 2 ? RowH2 : RowH3, mdInline(t.substr(h + 1)));
            else para(RowBody, mdInline(t));
        } else if (t == "---" || t == "***" || t == "___") {
            push(RowRule, "", 20.f);
        } else if (t[0] == '>') {
            std::string q = t.substr(t.size() > 1 && t[1] == ' ' ? 2 : 1);
            while (i + 1 < L.size() && !L[i + 1].empty() && L[i + 1][0] == '>') {
                const std::string &n = L[++i];
                q += " " + n.substr(n.size() > 1 && n[1] == ' ' ? 2 : 1);
            }
            para(RowQuote, mdInline(q));
        } else if (t[0] == '|') {
            // A table: its rows' cells (tab-separated), lined up in columns; the |---| line goes
            const size_t first = du.rows.size();
            std::vector<float> colW;
            for (; i < L.size() && !L[i].empty() && L[i][0] == '|'; ++i) {
                const std::string &tl = L[i];
                if (tl.find_first_not_of("|-: ") == std::string::npos) continue;
                std::string row;
                size_t a = 1, col = 0;
                while (a < tl.size()) {
                    size_t b = tl.find('|', a);
                    if (b == std::string::npos) b = tl.size();
                    std::string cell = tl.substr(a, b - a);
                    const size_t c0 = cell.find_first_not_of(' '), c1 = cell.find_last_not_of(' ');
                    cell = mdInline(c0 == std::string::npos ? std::string() : cell.substr(c0, c1 - c0 + 1));
                    if (b < tl.size() || !cell.empty()) {
                        if (col) row += '\t';
                        row += cell;
                        if (colW.size() <= col) colW.push_back(0.f);
                        colW[col] = std::max(colW[col], textWidth(ui_, cell, type::bodyLarge));
                        ++col;
                    }
                    a = b + 1;
                }
                push(RowTable, row, 28.f, du.rows.size() == first ? 1 : 0);
            }
            --i;
            // where each column starts, in mark ("x0,x1,…")
            std::string xs;
            float cx = 0.f;
            for (float cw : colW) { xs += std::to_string(int(cx)) + ","; cx += std::min(cw, tw * 0.6f) + 28.f; }
            for (size_t k = first; k < du.rows.size(); ++k) du.rows[k].mark = xs;
            y += 8.f;
        } else if (t.rfind("- ", 0) == 0 || t.rfind("* ", 0) == 0 || t.rfind("+ ", 0) == 0) {
            std::string item = t.substr(2), mark = "•";
            if (item.rfind("[ ] ", 0) == 0) { mark = "☐"; item = item.substr(4); }
            else if (item.rfind("[x] ", 0) == 0 || item.rfind("[X] ", 0) == 0) { mark = "☑"; item = item.substr(4); }
            para(RowBullet, mdInline(item), mark);
        } else if (numbered(t, &dot)) {
            para(RowBullet, mdInline(t.substr(dot + 2)), t.substr(0, dot + 1));
        } else {
            // A paragraph: its lines up to a blank line or another block
            std::string p = t;
            while (i + 1 < L.size() && !isBlockStart(L[i + 1]) && !numbered(L[i + 1], &dot)) {
                ++i;
                const size_t s0 = L[i].find_first_not_of(' ');
                p += " " + L[i].substr(s0 == std::string::npos ? 0 : s0);
            }
            para(RowBody, mdInline(p));
        }
    }
    if (box->linesCut) push(RowNote, "The first " + thousands(int64_t(L.size())) + " lines. Open it to see the rest.", 34.f);
    du.rowsH = y + 16.f;
}

// ── Find ──

void App::docFind() {
    auto &du = page_.docUi;
    auto box = page_.doc;
    if (!box) return;
    const std::string q = du.find.text;
    bool pdf = false;
    {
        std::lock_guard lk(box->mu);
        pdf = !box->pdf.empty();
        if (pdf && !q.empty() && !box->wordsAsked) {
            box->wordsAsked = true;
            std::thread([box, path = box->pdf, wake = wakeFn()] {
                auto words = doc::pdfWords(path);
                std::lock_guard lk2(box->mu);
                box->words = std::move(words);
                box->wordsReady = true;
                wake();
            }).detach();
        }
        du.wordsPending = pdf && !q.empty() && !box->wordsReady;
    }
    const std::string want = q + (pdf ? "\x02pdf" : "") + (du.wordsPending ? "\x03" : "");
    if (want == du.findFor) return;
    du.findFor = want;
    du.matches.clear();
    du.match = -1;
    if (q.empty()) return;
    if (pdf) {
        std::lock_guard lk(box->mu);
        if (!box->wordsReady) return;
        for (auto &h : doc::findWords(box->words, q)) {
            ItemPage::DocUi::Match m;
            m.page = h.page + 1;
            m.words = std::move(h.words);
            du.matches.push_back(std::move(m));
        }
    } else {
        const std::string lq = lower(q);
        for (size_t r = 0; r < du.rows.size() && du.matches.size() < 5000; ++r) {
            const std::string lt = lower(du.rows[r].text);
            for (size_t at = lt.find(lq); at != std::string::npos && du.matches.size() < 5000; at = lt.find(lq, at + lq.size())) {
                ItemPage::DocUi::Match m;
                m.row = int(r);
                m.at = at;
                m.len = lq.size();
                du.matches.push_back(m);
            }
        }
    }
    if (!du.matches.empty()) {
        du.match = 0;
        du.reveal = true;
    }
}

void App::docStepMatch(int dir) {
    auto &du = page_.docUi;
    if (du.matches.empty()) return;
    const int n = int(du.matches.size());
    du.match = ((du.match < 0 ? 0 : du.match + dir) % n + n) % n;
    du.reveal = true;
    dirty_ = true;
}

// ── Drawing ──

float App::drawDocPage(const FileItem *f, int idx, kit::Box area, float scroll, bool live, bool front) {
    auto &du = page_.docUi;
    const doc::Kind kind = pageDocKind(*f);
    if (front) {
        if (du.path != f->path) {
            if (focus_ >= 7 && focus_ <= 10) focus(0);  // a note being written is kept first
            du = {};
            du.path = f->path;
        }
        requestDoc(*f, kind);
    }
    const bool wide = area.w >= 940.f;
    const float pad = area.w < 640.f ? 16.f : 24.f;
    const bool media = kind == doc::Kind::Picture || kind == doc::Kind::Video || kind == doc::Kind::Audio;
    // A picture or a video (media_page.cpp): the picture, or a player, where the document goes
    auto preview = [&](Box pv) {
        if (kind == doc::Kind::Archive) { archivePreview(f, pv, live, front); return; }
        if (kind == doc::Kind::Package) { packagePreview(f, pv, live, front); return; }
        if (kind == doc::Kind::Windows) { winPreview(f, pv, live, front); return; }
        if (!media) { docPreview(f, pv, live, front); return; }
        doc::Info info;
        bool have = false;
        if (front && page_.doc) {
            std::lock_guard lk(page_.doc->mu);
            info = page_.doc->info;
            have = page_.doc->have;
        }
        if (kind == doc::Kind::Audio) audioPreview(f, info, have, pv, live, front);
        else mediaPreview(f, info, have, pv, live, front);
    };
    float bottom;
    if (wide) {
        const float panelW = area.w >= 1400.f ? 400.f : 360.f;
        const Box pv{area.x + pad, area.y + 16.f, area.w - panelW - pad * 3.f, std::max(200.f, area.h - 32.f)};
        preview(pv);
        bottom = docPanel(f, idx, pv.right() + pad, area.y + 16.f - scroll, panelW, area, live, front);
    } else {
        const float colW = std::min(area.w - pad * 2.f, 860.f);
        const float colX = area.x + (area.w - colW) * 0.5f;
        const Box pv{colX, area.y + 16.f - scroll, colW, std::clamp(area.h * 0.66f, 300.f, 760.f)};
        preview(pv);
        bottom = docPanel(f, idx, colX, pv.bottom() + 16.f, colW, area, live, front);
    }
    return bottom;
}

void App::docPreview(const FileItem *f, kit::Box pv, bool live, bool front) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const std::string pre = live ? "" : "peek/";
    fill(ui_, pv, 20.f, P.dark ? P.surfaceContainerLow : P.surfaceContainer);
    if (live) du.pvBox = pv;
    Box body{pv.x, pv.y + kToolbarH, pv.w, pv.h - kToolbarH};

    std::shared_ptr<ItemPage::DocBox> box = front ? page_.doc : nullptr;
    bool have = false, converting = false, pdfMode = false;
    int pages = 0;
    float pageW = 612.f, pageH = 792.f;
    doc::Kind kind = doc::Kind::None;
    if (box) {
        std::lock_guard lk(box->mu);
        have = box->have;
        converting = box->converting;
        pdfMode = !box->pdf.empty() && box->pages > 0;
        pages = box->pages;
        pageW = box->pageW;
        pageH = box->pageH;
        kind = box->kind;
    }
    if (!front) {
        // A neighbour sliding in: its thumbnail
        bool wake = false;
        auto th = thumbCache_.get(f->path, f->mime, f->mtimeSec, f->sizeBytes, wake);
        if (wake) dirty_ = true;
        if (th.image && th.image->width() > 0) {
            const Box in = pv.inset(28.f);
            const float s = std::min(in.w / float(th.image->width()), in.h / float(th.image->height()));
            const Box d{in.cx() - float(th.image->width()) * s / 2.f, in.cy() - float(th.image->height()) * s / 2.f,
                        float(th.image->width()) * s, float(th.image->height()) * s};
            SkPaint pt;
            ui_.canvas()->drawImageRect(th.image, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &pt);
        } else {
            kit::icon(ui_, f->icon, pv.cx(), pv.cy(), 120.f);
        }
        return;
    }

    // ── The toolbar: find, its steps, where you are, the viewer ──
    {
        const float fw = std::min(280.f, pv.w * 0.42f);
        searchField(ui_, "page/doc/find", {pv.x + 10.f, pv.y + 8.f, fw, 36.f}, du.find,
                    {.placeholder = "Find in the document", .hint = "Ctrl+F", .focused = focus_ == 7});
        float bx = pv.x + 10.f + fw + 6.f;
        iconButton(ui_, pre + "page/doc/find/prev", bx, pv.y + 8.f,
                   {.icon = "keyboard_arrow_up", .size = 36, .radius = 18.f, .enabled = !du.matches.empty(), .tip = "Previous (Shift+Enter)"});
        bx += 38.f;
        iconButton(ui_, pre + "page/doc/find/next", bx, pv.y + 8.f,
                   {.icon = "keyboard_arrow_down", .size = 36, .radius = 18.f, .enabled = !du.matches.empty(), .tip = "Next (Enter)"});
        bx += 44.f;
        std::string cnt;
        if (!du.find.text.empty())
            cnt = du.wordsPending ? "Reading…" : du.matches.empty() ? "None" : std::to_string(du.match + 1) + " of " + thousands(int64_t(du.matches.size()));
        float rx = pv.right() - 10.f - 36.f;
        const bool viewable = MediaViewer::isSupported(MediaViewer::detectViewerKind(f->path, f->mime));
        iconButton(ui_, pre + "page/doc/view", rx, pv.y + 8.f,
                   {.icon = viewable ? "open_in_full" : "open_in_new", .size = 36, .radius = 18.f,
                    .tip = viewable ? "Open in the viewer" : "Open it"});
        if (kind == doc::Kind::Markdown) {
            const std::vector<Segment> segs = {{"fmt", "Formatted", "", ""}, {"raw", "Plain text", "", ""}};
            const float sw = segmentedWidth(ui_, segs, 12.f);
            rx -= sw + 10.f;
            if (rx > bx + 60.f) segmented(ui_, pre + "page/doc/md", rx, pv.y + 8.f, segs, du.mdRaw ? "raw" : "fmt", true, 12.f);
        } else if (pdfMode) {
            // the page at a third of the way down
            const float pw = std::min(body.w - (body.w >= 620.f ? 116.f : 40.f), 920.f);
            const float ph = pw * pageH / std::max(1.f, pageW);
            const int cur = std::clamp(int((du.pvScroll + body.h / 3.f - 16.f) / (ph + 16.f)) + 1, 1, pages);
            const std::string t = "Page " + std::to_string(cur) + " of " + std::to_string(pages);
            rx -= textWidth(ui_, t, type::bodyMedium) + 14.f;
            if (rx > bx + 60.f) text(ui_, t, rx, midBaseline(ui_, type::bodyMedium, pv.y + 8.f, 36.f), type::bodyMedium, P.colorOnSurfaceVariant);
        }
        if (!cnt.empty()) text(ui_, elided(ui_, cnt, type::bodyMedium, std::max(0.f, rx - bx - 8.f)), bx, midBaseline(ui_, type::bodyMedium, pv.y + 8.f, 36.f),
                               type::bodyMedium, P.colorOnSurfaceVariant);
        fill(ui_, {pv.x, body.y - 1.f, pv.w, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    }

    Ui::Scope clip(ui_, body);
    const Rgba hl{1.f, 0.85f, 0.25f, 0.45f}, hlCur{1.f, 0.6f, 0.15f, 0.75f};

    if (pdfMode) {
        du.rows.clear();
        du.rowsKey.clear();
        docFind();
        // The page strip (wide enough), then the pages
        const bool strip = body.w >= 620.f;
        Box pagesBox = body;
        float dpr = ui_.canvas()->getTotalMatrix().getScaleX();
        if (dpr <= 0.f) dpr = 1.f;
        if (strip) {
            const Box sb{body.x, body.y, 92.f, body.h};
            du.stripBox = sb;
            pagesBox = {sb.right(), body.y, body.w - sb.w, body.h};
            fill(ui_, {sb.right() - 1.f, sb.y, 1.f, sb.h}, 0, fade(P.outlineVariant, 0.3f));
            const float tw = 60.f, th = tw * pageH / std::max(1.f, pageW);
            const float step = th + 24.f;
            du.stripMax = std::max(0.f, float(pages) * step + 12.f - sb.h);
            du.stripScroll = std::clamp(du.stripScroll, 0.f, du.stripMax);
            const float ph = std::min(pagesBox.w - 40.f, 920.f) * pageH / std::max(1.f, pageW);
            const int cur = std::clamp(int((du.pvScroll + body.h / 3.f - 16.f) / (ph + 16.f)) + 1, 1, pages);
            Ui::Scope sc(ui_, sb);
            const int first = std::max(1, int(du.stripScroll / step) + 1), last = std::min(pages, first + int(sb.h / step) + 1);
            for (int p = first; p <= last; ++p) {
                const Box tb{sb.x + (sb.w - tw) / 2.f, sb.y + 12.f + float(p - 1) * step - du.stripScroll, tw, th};
                fill(ui_, tb, 3.f, Rgba{0.97f, 0.96f, 0.94f, 1.f});
                sk_sp<SkImage> img;
                {
                    std::lock_guard lk(box->mu);
                    if (auto it = box->images.find({p, 128}); it != box->images.end()) img = it->second;
                }
                if (img) {
                    SkPaint pt;
                    ui_.canvas()->drawImageRect(img, tb.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &pt);
                } else {
                    docWantPage(p, 128);
                }
                if (p == cur) stroke(ui_, tb.inset(-2.f), 4.f, 2.f, P.primary);
                text(ui_, std::to_string(p), tb.cx(), tb.bottom() + 15.f, type::labelSmall, p == cur ? P.primary : P.colorOnSurfaceVariant, Align::Center);
                if (live) ui_.hit(pre + "page/doc/thumb/" + std::to_string(p), tb.inset(-4.f), 4.f, kClick);
            }
        } else {
            du.stripBox = {};
        }
        const float pw = std::min(pagesBox.w - 40.f, 920.f);
        const float ph = pw * pageH / std::max(1.f, pageW);
        const float gap = 16.f;
        du.pvMax = std::max(0.f, float(pages) * (ph + gap) + gap - pagesBox.h);
        if (du.reveal && du.match >= 0 && du.match < int(du.matches.size())) {
            const auto &m = du.matches[size_t(du.match)];
            float wy = 0.f;
            {
                std::lock_guard lk(box->mu);
                if (m.page - 1 < int(box->words.size()) && !m.words.empty()) wy = box->words[size_t(m.page - 1)][size_t(m.words[0])].y0;
            }
            du.pvScroll = gap + float(m.page - 1) * (ph + gap) + wy * (pw / std::max(1.f, pageW)) - pagesBox.h / 3.f;
            du.reveal = false;
        }
        du.pvScroll = std::clamp(du.pvScroll, 0.f, du.pvMax);
        const int px = std::min(2400, int(std::ceil(pw * dpr / 160.f)) * 160);
        Ui::Scope sc(ui_, pagesBox);
        const int first = std::max(1, int((du.pvScroll - gap) / (ph + gap)) + 1);
        for (int p = first; p <= pages; ++p) {
            const Box pb{pagesBox.x + (pagesBox.w - pw) / 2.f, pagesBox.y + gap + float(p - 1) * (ph + gap) - du.pvScroll, pw, ph};
            if (pb.y > pagesBox.bottom()) {
                docWantPage(p, px);  // the next one, ahead of the scroll
                break;
            }
            fill(ui_, pb, 2.f, Rgba{0.97f, 0.96f, 0.94f, 1.f});
            sk_sp<SkImage> img;
            {
                std::lock_guard lk(box->mu);
                if (auto it = box->images.find({p, px}); it != box->images.end()) img = it->second;
                else {
                    // Another width of it meanwhile (the window was resized), else the thumbnail
                    for (auto &[k, v] : box->images)
                        if (k.first == p && (!img || k.second > img->width())) img = v;
                }
            }
            if (!img || img->width() != px) docWantPage(p, px);
            if (img) {
                SkPaint pt;
                ui_.canvas()->drawImageRect(img, pb.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &pt);
            } else {
                text(ui_, "Page " + std::to_string(p) + "…", pb.cx(), pb.cy(), type::bodyMedium, Rgba{0.4f, 0.4f, 0.4f, 1.f}, Align::Center);
            }
            stroke(ui_, pb, 2.f, 1.f, fade(P.colorOnSurface, 0.10f));
            // Its matches
            if (!du.matches.empty()) {
                std::lock_guard lk(box->mu);
                const float s = pw / std::max(1.f, pageW);
                for (size_t mi = 0; mi < du.matches.size(); ++mi) {
                    const auto &m = du.matches[mi];
                    if (m.page != p || p - 1 >= int(box->words.size())) continue;
                    for (int wi : m.words) {
                        const auto &w = box->words[size_t(p - 1)][size_t(wi)];
                        fill(ui_, {pb.x + w.x0 * s - 1.f, pb.y + w.y0 * s - 1.f, (w.x1 - w.x0) * s + 2.f, (w.y1 - w.y0) * s + 2.f}, 2.f,
                             int(mi) == du.match ? hlCur : hl);
                    }
                }
            }
        }
        if (live) du.bodyBox = pagesBox;
    } else if (kind == doc::Kind::Office && (converting || !have || (box && box->info.paras.empty()))) {
        // LibreOffice is making the pages, or nothing to show without it
        std::string msg;
        bool err = false;
        {
            std::lock_guard lk(box->mu);
            if (box->converting) msg = "Making its pages with LibreOffice…";
            else if (!box->have) msg = "Reading it…";
            else if (!box->convertErr.empty()) { msg = box->convertErr; err = true; }
            else msg = "No preview without LibreOffice: install it to see the pages.";
        }
        kit::icon(ui_, f->icon, body.cx(), body.cy() - 30.f, 96.f);
        text(ui_, elided(ui_, msg, type::bodyLarge, body.w - 40.f), body.cx(), body.cy() + 50.f, type::bodyLarge,
             err ? P.errorColor : P.colorOnSurfaceVariant, Align::Center);
        du.pvMax = 0.f;
        if (live) du.bodyBox = body;
    } else if (!have) {
        text(ui_, "Reading it…", body.cx(), body.cy(), type::bodyLarge, P.colorOnSurfaceVariant, Align::Center);
        du.pvMax = 0.f;
    } else {
        // Text, Markdown, an Office file's text: rows
        du.stripBox = {};
        docLayoutRows(body.w);
        docFind();
        const bool mono = kind == doc::Kind::Text || (kind == doc::Kind::Markdown && du.mdRaw);
        const Mono m = monoFont(ui_);
        int maxNum = 1;
        for (const auto &r : du.rows) maxNum = std::max(maxNum, r.num);
        const float gutter = mono ? 16.f + m.cellW * float(std::to_string(maxNum).size()) : 0.f;
        const float tx = mono ? body.x + gutter + 14.f : body.x + 28.f;
        du.pvMax = std::max(0.f, du.rowsH + 24.f - body.h);
        if (du.reveal && du.match >= 0 && du.match < int(du.matches.size())) {
            du.pvScroll = du.rows[size_t(du.matches[size_t(du.match)].row)].y - body.h / 3.f;
            du.reveal = false;
        }
        du.pvScroll = std::clamp(du.pvScroll, 0.f, du.pvMax);
        const float top = body.y + 12.f - du.pvScroll;
        if (mono) fill(ui_, {body.x, body.y, gutter + 4.f, body.h}, 0, fade(P.colorOnSurface, 0.03f));
        // the first row in sight
        size_t r0 = size_t(std::upper_bound(du.rows.begin(), du.rows.end(), du.pvScroll - 12.f,
                                            [](float v, const ItemPage::DocUi::Row &r) { return v < r.y + r.h; }) - du.rows.begin());
        // the matches, by row
        std::vector<std::pair<int, size_t>> rowMatches;  // (row, match index)
        for (size_t mi = 0; mi < du.matches.size(); ++mi) rowMatches.push_back({du.matches[mi].row, mi});
        SkPaint ink;
        ink.setAntiAlias(true);
        for (size_t r = r0; r < du.rows.size(); ++r) {
            const auto &row = du.rows[r];
            const float ry = top + row.y;
            if (ry > body.bottom()) break;
            float x = tx;
            Font f0 = type::bodyLarge;
            Rgba color = P.colorOnSurface;
            float base = ry + 17.f;
            switch (row.style) {
            case RowH1: f0 = type::headlineSmall.bold(600); base = ry + 24.f; break;
            case RowH2: f0 = type::titleLarge.bold(600); base = ry + 21.f; break;
            case RowH3: f0 = type::titleMedium; base = ry + 18.f; break;
            case RowBullet: x += 26.f; break;
            case RowQuote:
                x += 26.f;
                color = P.colorOnSurfaceVariant;
                fill(ui_, {tx + 4.f, ry, 3.f, row.h}, 1.5f, fade(P.primary, 0.7f));
                break;
            case RowCode: fill(ui_, {tx - 6.f, ry, body.right() - tx - 22.f, row.h}, 0, fade(P.colorOnSurface, 0.06f)); x += 8.f; break;
            case RowRule: fill(ui_, {tx, ry + row.h / 2.f, body.right() - tx - 28.f, 1.f}, 0, fade(P.outlineVariant, 0.6f)); continue;
            case RowNote: {
                const Box nb{tx - 8.f, ry + 4.f, body.right() - tx - 20.f, row.h - 10.f};
                fill(ui_, nb, 10.f, fade(P.tertiaryContainer, 0.7f));
                glyph(ui_, "info", nb.x + 20.f, nb.cy(), 18, P.colorOnTertiaryContainer);
                text(ui_, elided(ui_, row.text, type::bodyMedium, nb.w - 48.f), nb.x + 38.f, midBaseline(ui_, type::bodyMedium, nb.y, nb.h),
                     type::bodyMedium, P.colorOnTertiaryContainer);
                continue;
            }
            default: break;
            }
            if (row.style == RowTable) {
                // its cells at their columns; the header row (num 1) in the title weight, a line under it
                std::vector<float> cols;
                for (size_t a = 0; a < row.mark.size();) {
                    const size_t b = row.mark.find(',', a);
                    cols.push_back(float(std::atoi(row.mark.c_str() + a)));
                    a = b == std::string::npos ? row.mark.size() : b + 1;
                }
                const Font tf = row.num == 1 ? type::titleMedium : type::bodyLarge;
                size_t a = 0, col = 0;
                for (;;) {
                    const size_t b = row.text.find('\t', a);
                    const std::string cell = row.text.substr(a, b == std::string::npos ? std::string::npos : b - a);
                    const float cx = x + (col < cols.size() ? cols[col] : 0.f);
                    for (auto it = std::lower_bound(rowMatches.begin(), rowMatches.end(), std::make_pair(int(r), size_t(0)));
                         it != rowMatches.end() && it->first == int(r); ++it) {
                        const auto &mm = du.matches[it->second];
                        if (mm.at < a || mm.at >= a + cell.size()) continue;
                        const float x0 = cx + textWidth(ui_, cell.substr(0, mm.at - a), tf);
                        const float x1 = cx + textWidth(ui_, cell.substr(0, std::min(cell.size(), mm.at - a + mm.len)), tf);
                        fill(ui_, {x0 - 1.f, ry + 3.f, x1 - x0 + 2.f, row.h - 6.f}, 3.f, int(it->second) == du.match ? hlCur : hl);
                    }
                    const float maxW = col + 1 < cols.size() ? cols[col + 1] - cols[col] - 12.f : body.right() - cx - 24.f;
                    text(ui_, elided(ui_, cell, tf, std::max(20.f, maxW)), cx, ry + 19.f, tf, P.colorOnSurface);
                    if (b == std::string::npos) break;
                    a = b + 1;
                    ++col;
                }
                if (row.num == 1) fill(ui_, {x, ry + row.h - 1.f, body.right() - x - 28.f, 1.f}, 0, fade(P.outlineVariant, 0.7f));
                continue;
            }
            const bool rowMono = row.style == RowMono || row.style == RowCode;
            if (row.style == RowMono && row.num > 0) {
                const std::string n = std::to_string(row.num);
                ink.setColor(SkColor4f{P.colorOnSurfaceVariant.r, P.colorOnSurfaceVariant.g, P.colorOnSurfaceVariant.b, 0.55f}.toSkColor());
                ui_.canvas()->drawSimpleText(n.data(), n.size(), SkTextEncoding::kUTF8, body.x + gutter - m.cellW * float(n.size()), ry + m.ascent, m.font, ink);
            }
            if (!row.mark.empty()) text(ui_, row.mark, x - 8.f, base, type::bodyLarge, P.colorOnSurfaceVariant, Align::Right);
            // Matches under the text
            for (auto it = std::lower_bound(rowMatches.begin(), rowMatches.end(), std::make_pair(int(r), size_t(0)));
                 it != rowMatches.end() && it->first == int(r); ++it) {
                const auto &mm = du.matches[it->second];
                float x0, x1;
                if (rowMono) {
                    const auto cps = codepoints(row.text);
                    const size_t c0 = size_t(std::lower_bound(cps.begin(), cps.end(), mm.at) - cps.begin());
                    const size_t c1 = size_t(std::lower_bound(cps.begin(), cps.end(), mm.at + mm.len) - cps.begin());
                    x0 = x + float(c0) * m.cellW;
                    x1 = x + float(c1) * m.cellW;
                } else {
                    x0 = x + textWidth(ui_, row.text.substr(0, mm.at), f0);
                    x1 = x + textWidth(ui_, row.text.substr(0, mm.at + mm.len), f0);
                }
                fill(ui_, {x0 - 1.f, ry + 1.f, x1 - x0 + 2.f, row.h - 2.f}, 3.f, int(it->second) == du.match ? hlCur : hl);
            }
            if (rowMono) {
                ink.setColor(SkColor4f{color.r, color.g, color.b, color.a}.toSkColor());
                ui_.canvas()->drawSimpleText(row.text.data(), row.text.size(), SkTextEncoding::kUTF8, x, ry + m.ascent, m.font, ink);
            } else {
                text(ui_, row.text, x, base, f0, color);
            }
        }
        if (live) du.bodyBox = body;
    }
    // The preview's scroll bar
    if (du.pvMax > 0.f && live) {
        const Box sb = du.bodyBox;
        const float contentH = du.pvMax + sb.h;
        const float thumbH = std::max(28.f, (sb.h - 16.f) * (sb.h / contentH));
        const float thumbY = sb.y + 8.f + (sb.h - 16.f - thumbH) * (du.pvScroll / du.pvMax);
        fill(ui_, {sb.right() - 7.f, thumbY, 3.f, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.45f));
    }
}

// ── The panel ──

float App::docPanel(const FileItem *f, int idx, float x, float y, float w, kit::Box area, bool live, bool front) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const std::string pre = live ? "" : "peek/";
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f, gap = 12.f;
    doc::Info info;
    bool have = false, saving = false;
    std::string readKey;
    std::shared_ptr<ItemPage::DocBox> box = front ? page_.doc : nullptr;
    if (box) {
        std::lock_guard lk(box->mu);
        info = box->info;
        have = box->have;
        readKey = box->key + "#" + std::to_string(box->gen);
    }
    if (front) {
        auto sv = page_.docSave;
        std::lock_guard lk(sv->mu);
        saving = sv->saving && sv->path == f->path;
        if (sv->done) {
            // A save came back: its undo (the file is read anew by its change)
            sv->done = false;
            if (!sv->err.empty()) toastError(sv->err);
            else if (!sv->backup.empty()) {
                ops::UndoStep step{ops::UndoStep::Replace, {{sv->backup, sv->path}}, {}};
                undo_.push_back(std::move(step));
                if (undo_.size() > 50) undo_.erase(undo_.begin());
                toastInfo("Saved the properties", "undo", "Undo");
            }
            fsModel_.refresh();
            dirty_ = true;
        }
    }
    if (front && have && du.propsFrom != readKey) {
        // A read came in: the fields take it, but for one being edited (changed, or with the keyboard)
        const std::string *was[4] = {&du.propsShown.title, &du.propsShown.author, &du.propsShown.subject, &du.propsShown.keywords};
        const std::string *now[4] = {&info.props.title, &info.props.author, &info.props.subject, &info.props.keywords};
        const bool first = du.propsFrom.empty();
        for (int k = 0; k < 4; ++k) {
            if (focus_ == 8 && du.propFocus == k) continue;
            if (first || du.props[k].text == *was[k]) du.props[k].set(*now[k], 0);
        }
        du.propsShown = info.props;
        du.propsFrom = readKey;
    }
    if (front && !du.noteLoaded && f->path == du.path) {
        du.noteShown = FsModel::readComment(f->path);
        du.note.setText(du.noteShown);
        du.noteLoaded = true;
    }

    // ── What it is, and its actions ──
    float h = 0.f;
    {
        const float tile = 64.f;
        std::string kindLabel = info.format.empty() ? f->kind : info.format;
        if (pageDocKind(*f) == doc::Kind::Archive && page_.arch && page_.arch->path == f->path) {
            std::lock_guard alk(page_.arch->mu);
            if (page_.arch->have && !page_.arch->info.format.empty()) kindLabel = page_.arch->info.format;
        }
        if (pageDocKind(*f) == doc::Kind::Package) {
            const Packages::Info *pi = packages_.info(f->path);
            const Packages::Format pf = Packages::formatOf(f->path);
            kindLabel = pf == Packages::Format::Rpm ? "RPM package" : pf == Packages::Format::Deb ? "Debian package"
                      : pf == Packages::Format::FlatpakRepo ? "Flatpak source" : pi && pi->isRuntime ? "Flatpak runtime" : "Flatpak app";
        }
        if (pageDocKind(*f) == doc::Kind::Windows) kindLabel = winKindLabel(*f);
        for (auto &c : kindLabel) c = char(std::toupper(static_cast<unsigned char>(c)));
        const float tx = x + cp + tile + 14.f, tw = w - cp - (tx - x);
        const auto nameLines = pageWrapText(ui_, f->label(), type::titleLarge, tw, 3);
        const float headH = std::max(tile, 20.f + float(nameLines.size()) * 28.f);
        // The card's height is last frame's (the actions wrap by width): drawn under them, then measured
        fill(ui_, {x, y, w, du.headH}, 20.f, cardFill);
        const float actTop = y + cp + headH + 14.f;
        const float actBottom = pageActions(f, idx, false, live, front, MediaViewer::isSupported(MediaViewer::detectViewerKind(f->path, f->mime)),
                                            x + cp, actTop, inner, area, true);
        h = actBottom + cp - y;
        if (std::abs(h - du.headH) > 0.5f && front) { du.headH = h; dirty_ = true; }
        const Box tb{x + cp, y + cp, tile, tile};
        fill(ui_, tb, 16.f, P.dark ? P.surfaceContainerHighest : P.surfaceContainerLow);
        // A picture or a video: its own picture, filling the tile
        bool drewThumb = false;
        if (const doc::Kind k = pageDocKind(*f); k == doc::Kind::Picture || k == doc::Kind::Video) {
            bool wake = false;
            auto th = thumbCache_.get(f->path, f->mime, f->mtimeSec, f->sizeBytes, wake);
            if (wake) dirty_ = true;
            if (th.image && th.image->width() > 0 && th.image->height() > 0) {
                const float iw = float(th.image->width()), ih = float(th.image->height());
                const float sc = std::max(tb.w / iw, tb.h / ih);
                SkCanvas *c = ui_.canvas();
                c->save();
                c->clipRRect(SkRRect::MakeRectXY(tb.sk(), 16.f, 16.f), true);
                c->drawImageRect(th.image, SkRect::MakeXYWH(tb.cx() - iw * sc / 2.f, tb.cy() - ih * sc / 2.f, iw * sc, ih * sc),
                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                c->restore();
                drewThumb = true;
            }
        }
        // A package: its app's own icon, unpacked from it
        if (!drewThumb && (pageDocKind(*f) == doc::Kind::Package || pageDocKind(*f) == doc::Kind::Windows)) {
            std::string icon;
            if (pageDocKind(*f) == doc::Kind::Windows) icon = winIcon(*f);  // an .exe's own
            else if (const Packages::Info *pi = packages_.info(f->path)) icon = pi->icon;
            if (sk_sp<SkImage> img = !icon.empty() ? kit::iconImage(icon, 96) : nullptr) {
                const Box ib = tb.inset(10.f);
                const float sc = std::min(ib.w / float(img->width()), ib.h / float(img->height()));
                ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(ib.cx() - float(img->width()) * sc / 2.f, ib.cy() - float(img->height()) * sc / 2.f,
                                                                  float(img->width()) * sc, float(img->height()) * sc),
                                            SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                drewThumb = true;
            }
        }
        if (!drewThumb) kit::icon(ui_, f->icon, tb.cx(), tb.cy(), 44.f);
        text(ui_, elided(ui_, kindLabel, type::labelLarge, tw), tx, y + cp + 13.f, type::labelLarge, P.primary);
        kit::lines(ui_, nameLines, tx, y + cp + 20.f + 22.f, 28.f, type::titleLarge, P.colorOnSurface);
        y += h + gap;
    }
    if (!front) return y;

    auto cardTitle = [&](float cy, const std::string &t, const std::string &right) {
        text(ui_, t, x + cp, cy + 16.f, type::titleSmall, P.colorOnSurface);
        if (!right.empty()) text(ui_, elided(ui_, right, type::bodySmall, inner * 0.6f), x + w - cp, cy + 16.f, type::bodySmall, muted, Align::Right);
    };

    // ── About (lazy WASM doc-cards for PDF/Office/Markdown/Text, media-cards for Picture/Video/Audio, built-in fallback) ──
    const doc::Kind dk = pageDocKind(*f);
    const bool isDocCardKind = dk == doc::Kind::Pdf || dk == doc::Kind::Markdown || dk == doc::Kind::Text || dk == doc::Kind::Office;
    const bool isMediaCardKind = dk == doc::Kind::Picture || dk == doc::Kind::Video || dk == doc::Kind::Audio;
    bool docCardsFallback = false;
    std::optional<InspectorDoc> docCardsDoc;
    if (front && isDocCardKind && docCardsWasm_.available()) {
        docCardsDoc = docCardsWasm_.inspectorFor(f->path, &docCardsFallback);
        if (!docCardsDoc && !docCardsFallback) docCardsWasm_.inspect(f->path);
    }
    bool mediaCardsFallback = false;
    std::optional<InspectorDoc> mediaCardsDoc;
    if (front && isMediaCardKind && mediaCardsWasm_.supports(f->path)) {
        mediaCardsDoc = mediaCardsWasm_.inspectorFor(f->path, &mediaCardsFallback);
        if (!mediaCardsDoc && !mediaCardsFallback) mediaCardsWasm_.inspect(f->path);
    }
    const bool useDocCards = docCardsDoc && !docCardsDoc->cards.empty();
    const bool useMediaCards = mediaCardsDoc && !mediaCardsDoc->cards.empty();
    if (useDocCards || useMediaCards) {
        InspectorDoc filtered = useDocCards ? *docCardsDoc : *mediaCardsDoc;
        if (useDocCards) {
            const bool hostEditsProps = have && info.hasProps && info.canEdit;
            if (hostEditsProps) {
                filtered.cards.erase(std::remove_if(filtered.cards.begin(), filtered.cards.end(),
                                                    [](const InspectorCard &c) { return c.title == "Properties"; }),
                                     filtered.cards.end());
            }
        } else if (useMediaCards) {
            // Audio keeps native audioCards() for editing & album tracks; Video keeps native mediaCards() when probed for track switching.
            const bool hostAudioCard = have && dk == doc::Kind::Audio;
            const bool hostVideoSwitch = have && dk == doc::Kind::Video &&
                                         (info.video.audio.size() > 1 || !info.video.subs.empty() || !info.video.chapters.empty());
            filtered.cards.erase(std::remove_if(filtered.cards.begin(), filtered.cards.end(),
                                                [&](const InspectorCard &c) {
                                                    if (hostAudioCard && c.title == "Track") return true;
                                                    if (hostVideoSwitch && (c.title == "Tracks" || c.title == "Chapters")) return true;
                                                    return false;
                                                }),
                                 filtered.cards.end());
        }
        const std::string loc = FsModel::collapseHome(fs::path(f->path).parent_path().string());
        for (auto &c : filtered.cards) {
            if (c.title == "About") {
                c.rows.push_back({"Changed", f->modified, ""});
                c.rows.push_back({"Location", loc, ""});
                break;
            }
        }
        y = drawInspectorCards(filtered, x, y, w, live);
    } else {
        struct Big { std::string v, label; };
        std::vector<Big> bigs;
        if (have) {
            if (info.pages > 0) bigs.push_back({thousands(info.pages), info.pages == 1 ? info.pagesNoun.substr(0, info.pagesNoun.size() - 1) : info.pagesNoun});
            if (info.kind == doc::Kind::Text) {
                if (info.lines >= 0) bigs.push_back({thousands(info.lines), info.lines == 1 ? "line" : "lines"});
                if (!info.encoding.empty()) bigs.push_back({info.encoding, "text"});
                if (!info.lineEnds.empty()) bigs.push_back({info.lineEnds, "line ends"});
            } else {
                if (info.words >= 0) bigs.push_back({thousands(info.words), info.words == 1 ? "word" : "words"});
                if (info.words > 0) bigs.push_back({std::to_string(std::max<int64_t>(1, (info.words + 115) / 230)) + " min", "to read"});
                if (info.kind == doc::Kind::Markdown && info.lines >= 0) bigs.push_back({thousands(info.lines), "lines"});
            }
        }
        std::vector<std::pair<std::string, std::string>> facts;
        if (have && (info.kind == doc::Kind::Picture || info.kind == doc::Kind::Video || info.kind == doc::Kind::Audio)) {
            std::vector<std::pair<std::string, std::string>> mb;
            mediaAboutRows(*f, info, mb, facts);
            for (auto &[v, l] : mb) bigs.push_back({v, l});
        } else if (pageDocKind(*f) == doc::Kind::Archive) {
            std::vector<std::pair<std::string, std::string>> mb;
            archiveAboutRows(*f, mb, facts);
            for (auto &[v, l] : mb) bigs.push_back({v, l});
        } else if (pageDocKind(*f) == doc::Kind::Package) {
            std::vector<std::pair<std::string, std::string>> mb;
            packageAboutRows(*f, mb, facts);
            for (auto &[v, l] : mb) bigs.push_back({v, l});
        } else if (pageDocKind(*f) == doc::Kind::Windows) {
            std::vector<std::pair<std::string, std::string>> mb;
            winAboutRows(*f, mb, facts);
            for (auto &[v, l] : mb) bigs.push_back({v, l});
        } else {
            facts = {{"Size", f->size}, {"Changed", f->modified}};
            if (!info.created.empty()) facts.push_back({"Created", info.created});
            else if (const Details::Info d = details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes); !d.created.empty()) facts.push_back({"Created", d.created});
            if (!info.creator.empty()) facts.push_back({"Made with", info.creator});
            if (!info.pageSize.empty()) facts.push_back({"Page size", info.pageSize});
            if (!info.lastSavedBy.empty()) facts.push_back({"Last saved by", info.lastSavedBy});
            if (info.kind == doc::Kind::Text && info.lines < 0) facts.push_back({"Lines", "More than this page reads"});
            facts.push_back({"Location", FsModel::collapseHome(fs::path(f->path).parent_path().string())});
        }
        const float labW = 104.f;
        float fh = 0.f;
        std::vector<std::vector<std::string>> vals;
        for (const auto &[k, v] : facts) {
            vals.push_back(pageWrapText(ui_, v, type::bodyMedium, inner - labW, 2));
            fh += float(std::max<size_t>(1, vals.back().size())) * 19.f + 4.f;
        }
        const float bigH = bigs.empty() ? (have ? 0.f : 46.f) : 52.f;
        const Box card{x, y, w, cp + 24.f + bigH + fh + cp - 4.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "About", "");
        float cy = card.y + cp + 24.f;
        if (!have) {
            fill(ui_, {x + cp, cy + 6.f, inner * 0.6f, 22.f}, 8.f, fade(P.colorOnSurface, 0.07f));
        } else {
            float bx = x + cp;
            for (const auto &b : bigs) {
                const float bw = std::max(textWidth(ui_, b.v, type::titleLarge.bold(600)), textWidth(ui_, b.label, type::bodySmall));
                if (bx + bw > x + w - cp) break;
                text(ui_, b.v, bx, cy + 24.f, type::titleLarge.bold(600), P.colorOnSurface);
                text(ui_, b.label, bx, cy + 42.f, type::bodySmall, muted);
                bx += bw + 22.f;
            }
        }
        cy += bigH;
        for (size_t k = 0; k < facts.size(); ++k) {
            text(ui_, facts[k].first, x + cp, cy + 14.f, type::bodyMedium, muted);
            kit::lines(ui_, vals[k], x + cp + labW, cy + 14.f, 19.f, type::bodyMedium, P.colorOnSurface);
            cy += float(std::max<size_t>(1, vals[k].size())) * 19.f + 4.f;
        }
        y = card.bottom() + gap;
    }
    // A picture's camera and place (from media-cards when active); a video's interactive tracks and chapters
    if (have && ((info.kind == doc::Kind::Picture && !useMediaCards) || info.kind == doc::Kind::Video)) y = mediaCards(info, x, y, w, live);
    // An audio file's tags (edited in place) and its album's tracks
    if (have && info.kind == doc::Kind::Audio) y = audioCards(*f, info, x, y, w, live);
    // An archive's kinds, its largest files, a test
    if (pageDocKind(*f) == doc::Kind::Archive) y = archiveCards(*f, x, y, w, live);
    // A package: the installed version beside this one
    if (pageDocKind(*f) == doc::Kind::Package) y = packageCards(*f, x, y, w, live);

    // ── Properties: the document's own (host handles interactive editing; read-only comes from doc-cards) ──
    if (have && info.hasProps && (!useDocCards || info.canEdit)) {
        static const char *const kLabels[4] = {"Title", "Author", "Subject", "Keywords"};
        const bool edit = info.canEdit && live;
        bool dirty = false;
        const std::string *shown[4] = {&du.propsShown.title, &du.propsShown.author, &du.propsShown.subject, &du.propsShown.keywords};
        for (int k = 0; k < 4; ++k) dirty = dirty || du.props[k].text != *shown[k];
        float hgt = cp + 24.f + 18.f;
        hgt += edit ? 4.f * (18.f + 40.f + 8.f) : 4.f * 22.f;
        if (edit && (dirty || saving)) hgt += 46.f;
        if (!info.editWhy.empty() && !info.canEdit) hgt += 20.f;
        const Box card{x, y, w, hgt + cp - 8.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Properties", info.kind == doc::Kind::Markdown ? "Front matter" : "In the file");
        float cy = card.y + cp + 22.f;
        text(ui_, elided(ui_, info.kind == doc::Kind::Markdown ? "The --- block at its top" : "What readers and search show for it",
                         type::bodySmall, inner), x + cp, cy + 12.f, type::bodySmall, muted);
        cy += 20.f;
        for (int k = 0; k < 4; ++k) {
            if (edit) {
                text(ui_, kLabels[k], x + cp, cy + 13.f, type::labelMedium, muted);
                cy += 18.f;
                const bool changed = du.props[k].text != *shown[k];
                static const char *const kAdd[4] = {"Add a title", "Add an author", "Add a subject", "Add keywords, comma-separated"};
                textField(ui_, pre + "page/doc/prop/" + std::to_string(k), {x + cp, cy, inner, 40.f}, du.props[k],
                          {.placeholder = kAdd[k], .focused = focus_ == 8 && du.propFocus == k});
                if (changed) stroke(ui_, Box{x + cp, cy, inner, 40.f}.inset(-1.f), 11.f, 1.5f, P.warningOrange);
                cy += 40.f + 8.f;
            } else {
                text(ui_, kLabels[k], x + cp, cy + 15.f, type::bodyMedium, muted);
                const std::string v = shown[k]->empty() ? "None" : *shown[k];
                text(ui_, elided(ui_, v, type::bodyMedium, inner - 104.f), x + cp + 104.f, cy + 15.f, type::bodyMedium,
                     shown[k]->empty() ? fade(muted, 0.7f) : P.colorOnSurface);
                cy += 22.f;
            }
        }
        if (edit && (dirty || saving)) {
            cy += 6.f;
            PillSpec save{.text = saving ? "Saving…" : "Save to the file", .icon = "save", .variant = PillVariant::Filled, .compact = true,
                          .enabled = !saving};
            const float sw = pillWidth(ui_, save);
            pillButton(ui_, "page/doc/save", x + cp, cy, save);
            pillButton(ui_, "page/doc/revert", x + cp + sw + 8.f, cy,
                       {.text = "Put back", .variant = PillVariant::Text, .compact = true, .enabled = !saving});
            ui_.tip("page/doc/save", "Writes a new copy over it, keeping its date. Undo is offered after.");
            cy += 40.f;
        }
        if (!info.editWhy.empty() && !info.canEdit) text(ui_, elided(ui_, info.editWhy, type::bodySmall, inner), x + cp, cy + 14.f, type::bodySmall, muted);
        y = card.bottom() + gap;
    }

    // ── Tags and a note ──
    {
        const bool can = have && info.canTag && live;
        // the chips, wrapped
        struct Chip { std::string t; float w; };
        std::vector<Chip> chips;
        for (const auto &t : info.tags) chips.push_back({t, textWidth(ui_, t, type::labelLarge) + 24.f + (can ? 24.f : 0.f)});
        const float inW = 150.f;
        float cx = 0.f;
        int rows = 1;
        for (const auto &c : chips) {
            if (cx > 0.f && cx + c.w > inner) { ++rows; cx = 0.f; }
            cx += c.w + 6.f;
        }
        if (can && cx > 0.f && cx + inW > inner) ++rows;
        if (!can && chips.empty()) rows = 0;
        const float noteH = 76.f;
        float hgt = cp + 24.f + float(rows) * 38.f + (can ? noteH + 10.f : 22.f);
        const Box card{x, y, w, hgt + cp - 6.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Tags and a note", "");
        float cy = card.y + cp + 26.f;
        float chx = x + cp;
        for (size_t k = 0; k < chips.size(); ++k) {
            const auto &c = chips[k];
            if (chx > x + cp && chx + c.w > x + w - cp) { chx = x + cp; cy += 38.f; }
            const Rgba col = tagColor(P, c.t);
            const Box cb{chx, cy, c.w, 30.f};
            fill(ui_, cb, 15.f, fade(col, P.dark ? 0.28f : 0.20f));
            text(ui_, c.t, cb.x + 12.f, midBaseline(ui_, type::labelLarge, cb.y, cb.h), type::labelLarge, P.colorOnSurface);
            if (can) {
                iconButton(ui_, "page/doc/tag/rm/" + std::to_string(k), cb.right() - 28.f, cb.y + 3.f,
                           {.icon = "close", .size = 24, .radius = 12.f, .tip = "Remove the tag"});
            }
            chx += c.w + 6.f;
        }
        if (can) {
            if (chx > x + cp && chx + inW > x + w - cp) { chx = x + cp; cy += 38.f; }
            textField(ui_, "page/doc/tagin", {chx, cy - 3.f, std::min(inW + 40.f, x + w - cp - chx), 36.f}, du.tagIn,
                      {.placeholder = "Add a tag", .icon = "sell", .focused = focus_ == 9});
            cy += 38.f + 6.f;
            const Box nb{x + cp, cy, inner, noteH};
            du.noteBox = nb;
            ui_.hit("page/doc/note", nb, 10.f, kClick | kDrag);
            if (ui_.access()) ui_.describe("page/doc/note", nb, du.note.access("Note", focus_ == 10));
            fill(ui_, nb, 10.f, P.dark ? P.surfaceContainerLow : P.surfaceContainerLowest);
            stroke(ui_, nb, 10.f, focus_ == 10 ? 2.f : 1.f, focus_ == 10 ? P.primary : fade(P.outline, 0.5f));
            du.note.draw(ui_, nb.inset(10.f, 8.f), {.font = type::bodyMedium, .placeholder = "A note about this file", .focused = focus_ == 10});
        } else {
            if (rows > 0) cy += 38.f;
            text(ui_, elided(ui_, !have ? "" : info.canTag ? "" : "This drive can’t hold tags or a note, or you can’t change the file.",
                             type::bodySmall, inner), x + cp, cy + 10.f, type::bodySmall, muted);
        }
        y = card.bottom() + gap;
    }

    // ── Where it came from: the app that downloaded or saved it, and the link ──
    if (!f->path.empty() && f->path[0] == '/') {
        const float h = pageSourceCard(f->path, have ? info.origin : std::string(), have ? info.referrer : std::string(), x, y, w, live);
        if (h > 0.f) y += h + gap;
    }

    // ── Owner and permissions (page_perms.cpp) ──
    if (front && !f->path.empty() && f->path[0] == '/') {
        const Details::Info di = details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes);
        const float h = pagePermsCard(f->path, di, x, y, w, live, live && pageHasTerminal(*f));
        if (h > 0.f) y += h + gap;
    }

    // ── Related ──
    if (have && !info.related.empty()) {
        const float rh = 46.f;
        const Box card{x, y, w, cp + 24.f + float(info.related.size()) * rh + cp - 8.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Related", "");
        float cy = card.y + cp + 22.f;
        for (size_t k = 0; k < info.related.size(); ++k) {
            const auto &r = info.related[k];
            const Box row{x + cp - 8.f, cy, inner + 16.f, rh};
            const std::string id = pre + "page/doc/rel/" + std::to_string(k);
            if (live) stateLayer(ui_, id, row, 12.f, P.colorOnSurface, {.zoomHover = false});
            const std::string name = fs::path(r.path).filename().string();
            kit::icon(ui_, FsModel::detectKindAndIcon(name, false, false, false).second, row.x + 22.f, row.cy(), 28.f);
            text(ui_, elided(ui_, name, type::bodyMedium, row.w - 56.f), row.x + 44.f, row.y + 19.f, type::bodyMedium, P.colorOnSurface);
            text(ui_, elided(ui_, r.why, type::bodySmall, row.w - 56.f), row.x + 44.f, row.y + 36.f, type::bodySmall, muted);
            cy += rh;
        }
        y = card.bottom() + gap;
    }
    return y;
}

// ── Input ──

bool App::docPageButton(const kit::Event &e, uint32_t b, bool down, int idx) {
    auto &du = page_.docUi;
    const auto &items = fsModel_.items();
    if (idx < 0 || idx >= int(items.size())) return false;
    const FileItem &f = items[size_t(idx)];
    if (pageDocKind(f) == doc::Kind::None || page_.selection) return false;
    if (pageDocKind(f) == doc::Kind::Audio && audioPageButton(e, b, down, f)) return true;
    if (pageDocKind(f) == doc::Kind::Archive && archivePageButton(e, b, down, f)) return true;
    if (pageDocKind(f) == doc::Kind::Package && packagePageButton(e, b, down, f)) return true;
    if (pageDocKind(f) == doc::Kind::Windows && winPageButton(e, f)) return true;
    if ((pageDocKind(f) == doc::Kind::Picture || pageDocKind(f) == doc::Kind::Video || pageDocKind(f) == doc::Kind::Audio) &&
        mediaPageButton(e, b, down, f))
        return true;
    if (b == Ui::kLeftButton && down) {
        // The fields take the keyboard on the press
        std::string tail;
        if (e.is("page/doc/find")) { focus(7); return true; }
        if (e.under("page/doc/prop/", &tail)) {
            const int k = std::clamp(std::atoi(tail.c_str()), 0, 3);
            if (focus_ == 8 && du.propFocus == k) return true;
            focus(0);
            du.propFocus = k;
            du.props[k].cursor = du.props[k].text.size();
            focus(8);
            return true;
        }
        if (e.is("page/doc/tagin")) { focus(9); return true; }
        if (e.is("page/doc/note")) {
            focus(10);
            du.note.press(ui_, float(px_) - du.noteBox.x - 10.f, float(py_) - du.noteBox.y - 8.f, (input_.mods() & 1) != 0, 1);
            dirty_ = true;
            return true;
        }
        if (focus_ >= 7 && focus_ <= 10 && !e.under("page/doc/find/")) focus(0);
        return false;
    }
    if (e.kind != Event::Click) return false;
    std::string tail;
    if (e.is("page/doc/find/next")) docStepMatch(1);
    else if (e.is("page/doc/find/prev")) docStepMatch(-1);
    else if (e.is("page/doc/find/clear")) { du.find.clear(0); focus(7); }
    else if (e.is("page/doc/view")) {
        const std::string path = f.path;
        const bool viewable = MediaViewer::isSupported(MediaViewer::detectViewerKind(f.path, f.mime));
        closePage();
        if (viewable) mediaViewer_.open(path, visibleItems(), {}, true);
        else openItem(idx);
    }
    else if (e.under("page/doc/md/", &tail)) { du.mdRaw = tail == "raw"; du.pvScroll = 0.f; }
    else if (e.under("page/doc/thumb/", &tail)) {
        auto box = page_.doc;
        if (box) {
            float pw = 612.f, ph = 792.f;
            {
                std::lock_guard lk(box->mu);
                pw = box->pageW;
                ph = box->pageH;
            }
            const Box pb = du.bodyBox;
            const float w = std::min(pb.w - 40.f, 920.f);
            du.pvScroll = float(std::atoi(tail.c_str()) - 1) * (w * ph / std::max(1.f, pw) + 16.f);
        }
    }
    else if (e.is("page/doc/save")) docSaveProps();
    else if (e.is("page/doc/revert")) {
        if (focus_ == 8) focus(0);
        const std::string *shown[4] = {&du.propsShown.title, &du.propsShown.author, &du.propsShown.subject, &du.propsShown.keywords};
        for (int k = 0; k < 4; ++k) du.props[k].set(*shown[k], monoMs());
    }
    else if (e.under("page/doc/tag/rm/", &tail)) docRemoveTag(size_t(std::atoi(tail.c_str())));
    else if (e.is("page/doc/origin")) {
        const std::string url = pageOriginUrl_;
        if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) spawnDetached({"xdg-open", url});
    }
    else if (e.under("page/doc/rel/", &tail)) {
        std::string path;
        if (auto box = page_.doc) {
            std::lock_guard lk(box->mu);
            const size_t k = size_t(std::atoi(tail.c_str()));
            if (k < box->info.related.size()) path = box->info.related[k].path;
        }
        if (!path.empty()) {
            bool here = false;
            for (size_t i = 0; i < items.size(); ++i)
                if (items[i].path == path) { here = true; break; }
            if (here) {
                const int cur = pageIndex();
                (void)cur;
                for (size_t i = 0; i < items.size(); ++i)
                    if (items[i].path == path) {
                        page_.path = page_.shownPath = path;
                        page_.scroll = 0.f;
                        pageResetFolder();
                        if (!pagePooled()) {
                            selectedPaths_ = {path};
                            selectedItem_ = selectAnchor_ = lastToggledItem_ = int(i);
                        }
                        requestPeek(items[i]);
                        ui_.snap("page/slide", page_.width * 0.25f);
                        break;
                    }
            } else {
                pageOpenInside(fs::path(path).parent_path().string(), path);
            }
        }
    }
    else return false;
    dirty_ = true;
    return true;
}

bool App::pageDocKey(uint32_t sym, uint32_t mods) {
    auto &du = page_.docUi;
    const bool enter = sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter;
    if (focus_ == 7) {
        if (sym == XKB_KEY_Escape) {
            if (!du.find.text.empty()) du.find.clear(monoMs());
            else focus(0);
            dirty_ = true;
            return true;
        }
        if (enter) { docStepMatch((mods & MS_MOD_SHIFT) ? -1 : 1); return true; }
        return false;
    }
    if (focus_ == 8 && du.audioEditing) return audioPageKey(sym, mods);
    if (focus_ == 8 && page_.arch && page_.arch->path == du.path) return archivePageKey(sym, mods);
    if (focus_ == 8) {
        if (sym == XKB_KEY_Escape) {
            const std::string *shown[4] = {&du.propsShown.title, &du.propsShown.author, &du.propsShown.subject, &du.propsShown.keywords};
            du.props[du.propFocus].set(*shown[du.propFocus], monoMs());
            focus(0);
            return true;
        }
        if (enter) { focus(0); docSaveProps(); return true; }
        return false;
    }
    if (focus_ == 9) {
        if (sym == XKB_KEY_Escape) { du.tagIn.clear(monoMs()); focus(0); return true; }
        if (enter) { docAddTags(du.tagIn.text); du.tagIn.clear(monoMs()); dirty_ = true; return true; }
        return false;
    }
    if (focus_ == 10) {
        if (sym == XKB_KEY_Escape) { du.note.setText(du.noteShown); focus(0); return true; }
        if (enter && (mods & MS_MOD_CTRL)) { focus(0); return true; }  // focus(0) keeps it
        if (du.note.key(ui_, sym, mods, monoMs()) != kit::TextArea::Key::No) dirty_ = true;
        return true;
    }
    return false;
}

bool App::pageDocNavKey(uint32_t sym, uint32_t mods) {
    const int idx = pageIndex();
    if (idx < 0 || page_.selection || pageDocKind(fsModel_.items()[size_t(idx)]) == doc::Kind::None) return false;
    auto &du = page_.docUi;
    if (const doc::Kind k = pageDocKind(fsModel_.items()[size_t(idx)]); k == doc::Kind::Picture || k == doc::Kind::Video || k == doc::Kind::Audio)
        return mediaPageKey(sym, mods, fsModel_.items()[size_t(idx)]);
    if (pageDocKind(fsModel_.items()[size_t(idx)]) == doc::Kind::Archive) return archivePageKey(sym, mods);
    if (pageDocKind(fsModel_.items()[size_t(idx)]) == doc::Kind::Windows) return winPageKey(sym, mods);
    if (pageDocKind(fsModel_.items()[size_t(idx)]) == doc::Kind::Package) {
        // Its left side scrolls; Backspace goes back from the files or the scripts
        if ((mods & MS_MOD_CTRL) || (mods & MS_MOD_ALT)) return false;
        const float step = std::max(120.f, du.pvBox.h - 60.f);
        float d = 0.f;
        switch (sym) {
        case XKB_KEY_Up: d = -60.f; break;
        case XKB_KEY_Down: d = 60.f; break;
        case XKB_KEY_Page_Up: d = -step; break;
        case XKB_KEY_Page_Down: d = step; break;
        case XKB_KEY_Home: d = -1e9f; break;
        case XKB_KEY_End: d = 1e9f; break;
        case XKB_KEY_BackSpace:
            if (du.pkgView == 0) return false;
            du.pkgView = 0;
            du.pkgScroll = 0.f;
            dirty_ = true;
            return true;
        default: return false;
        }
        if (du.pkgMax <= 0.f) return false;
        du.pkgScroll = std::clamp(du.pkgScroll + d, 0.f, du.pkgMax);
        dirty_ = true;
        return true;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_f || sym == XKB_KEY_F)) { focus(7); return true; }
    if ((mods & MS_MOD_CTRL) || (mods & MS_MOD_ALT)) return false;
    const float pageY = std::max(120.f, du.bodyBox.h - 60.f);
    float d = 0.f;
    switch (sym) {
    case XKB_KEY_Up: d = -60.f; break;
    case XKB_KEY_Down: d = 60.f; break;
    case XKB_KEY_Page_Up: d = -pageY; break;
    case XKB_KEY_Page_Down: d = pageY; break;
    case XKB_KEY_Home: d = -1e9f; break;
    case XKB_KEY_End: d = 1e9f; break;
    default: return false;
    }
    // At its end (or nothing to scroll in it): the page scrolls on, as a nested scroller hands over
    if (d > 0.f && du.pvScroll >= du.pvMax - 0.5f) return false;
    if (d < 0.f && du.pvScroll <= 0.5f) return false;
    du.pvScroll = std::clamp(du.pvScroll + d, 0.f, du.pvMax);
    dirty_ = true;
    return true;
}

bool App::pageDocWheel(double dx, double dy, int v120y, uint32_t source) {
    auto &du = page_.docUi;
    (void)source;
    if (!page_.selection && std::abs(dy) >= std::abs(dx)) {
        const int mi = pageIndex();
        if (mi >= 0 && pageDocKind(fsModel_.items()[size_t(mi)]) == doc::Kind::Picture) {
            if (mediaPageWheel(dy, v120y)) return true;
        }
        if (mi >= 0 && pageDocKind(fsModel_.items()[size_t(mi)]) == doc::Kind::Audio) {
            if (audioPageWheel(dy, v120y)) return true;
        }
        // An archive: the list scrolls under the pointer; elsewhere the page does
        if (mi >= 0 && pageDocKind(fsModel_.items()[size_t(mi)]) == doc::Kind::Archive) return archivePageWheel(dy, v120y);
        if (mi >= 0 && pageDocKind(fsModel_.items()[size_t(mi)]) == doc::Kind::Package) return packagePageWheel(dy, v120y);
        if (mi >= 0 && pageDocKind(fsModel_.items()[size_t(mi)]) == doc::Kind::Windows) return winPageWheel(dy, v120y);
    }
    if (page_.selection || du.pvBox.w <= 0.f || !du.pvBox.contains(float(px_), float(py_))) return false;
    if (std::abs(dx) > std::abs(dy)) return false;  // sideways: the page's swipe
    const int idx = pageIndex();
    if (idx < 0 || pageDocKind(fsModel_.items()[size_t(idx)]) == doc::Kind::None) return false;
    const float d = v120y != 0 ? float(v120y) / 120.f * 64.f : float(dy);
    if (du.stripBox.w > 0.f && du.stripBox.contains(float(px_), float(py_))) du.stripScroll = std::clamp(du.stripScroll + d, 0.f, du.stripMax);
    else du.pvScroll = std::clamp(du.pvScroll + d, 0.f, du.pvMax);
    dirty_ = true;
    return true;
}

// ── Changes ──

void App::docAddTags(const std::string &text) {
    auto box = page_.doc;
    if (!box) return;
    std::string path;
    std::vector<std::string> tags;
    {
        std::lock_guard lk(box->mu);
        path = box->path;
        tags = box->info.tags;
    }
    for (auto &t : doc::parseTags(text)) tags.push_back(t);
    const std::string err = doc::writeTags(path, tags);
    if (!err.empty()) { toastError(err); return; }
    std::lock_guard lk(box->mu);
    box->info.tags = doc::readTags(path);
    dirty_ = true;
}

void App::docRemoveTag(size_t k) {
    auto box = page_.doc;
    if (!box) return;
    std::string path;
    std::vector<std::string> tags;
    {
        std::lock_guard lk(box->mu);
        path = box->path;
        tags = box->info.tags;
    }
    if (k >= tags.size()) return;
    tags.erase(tags.begin() + long(k));
    const std::string err = doc::writeTags(path, tags);
    if (!err.empty()) { toastError(err); return; }
    std::lock_guard lk(box->mu);
    box->info.tags = doc::readTags(path);
    dirty_ = true;
}

void App::docCommitNote() {
    auto &du = page_.docUi;
    if (du.path.empty() || !du.noteLoaded || du.note.text() == du.noteShown) return;
    if (FsModel::writeComment(du.path, du.note.text())) {
        du.noteShown = du.note.text();
        details_.invalidate();
    } else {
        toastError("Couldn’t keep the note: this drive can’t hold one, or you can’t change the file.");
    }
}

void App::docSaveProps() {
    auto &du = page_.docUi;
    auto box = page_.doc;
    auto sv = page_.docSave;
    if (!box) return;
    doc::Props p{du.props[0].text, du.props[1].text, du.props[2].text, du.props[3].text};
    std::string path;
    doc::Kind kind;
    {
        std::lock_guard lk(box->mu);
        if (!box->info.canEdit || p == du.propsShown) return;
        path = box->path;
        kind = box->kind;
    }
    {
        std::lock_guard lk(sv->mu);
        if (sv->saving) return;
        sv->saving = true;
        sv->path = path;
    }
    std::thread([sv, p, path, kind, wake = wakeFn()] {
        std::string backup;
        const std::string err = doc::writeProps(path, kind, p, &backup);
        {
            std::lock_guard lk(sv->mu);
            sv->saving = false;
            sv->done = true;
            sv->err = err;
            sv->backup = backup;
        }
        wake();
    }).detach();
    dirty_ = true;
}


// The page's "Where it came from" card: the app that downloaded or saved the file (the file tracker,
// as the details pane shows it) and the link: the file's own xdg.origin.url, else the browser
// history's. Returns its height (0: nothing known, nothing drawn).
float App::pageSourceCard(const std::string &path, const std::string &fileOrigin, const std::string &referrer,
                          float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const auto &wr = TrackerIndex::instance().writerFor(path);
    std::string origin = fileOrigin.empty() ? FsModel::originUrl(path) : fileOrigin;
    if (origin.empty()) origin = wr.sourceUrl;
    if (wr.name.empty() && origin.empty()) return 0.f;
    if (live) pageOriginUrl_ = origin;

    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f;
    const bool ref = !origin.empty() && !referrer.empty() && hostOf(referrer) != hostOf(origin);
    const float appH = wr.name.empty() ? 0.f : 44.f, linkH = origin.empty() ? 0.f : 44.f;
    const Box card{x, y, w, cp + 24.f + appH + linkH + (ref ? 20.f : 0.f) + cp - 6.f};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, "Where it came from", x + cp, card.y + cp - 4.f + 16.f, type::titleSmall, P.colorOnSurface);
    float ry = card.y + cp + 22.f;
    const bool downloads = path.rfind(FsModel::xdgDir("DOWNLOAD") + "/", 0) == 0;
    if (!wr.name.empty()) {
        const Box row{x + cp - 8.f, ry, inner + 16.f, appH};
        if (!wr.icon.empty()) kit::icon(ui_, wr.icon, row.x + 20.f, row.cy(), 24);
        else glyph(ui_, "apps", row.x + 20.f, row.cy(), 20, P.primary);
        const bool dl = downloads || !origin.empty();
        text(ui_, elided(ui_, (dl ? "Downloaded by " : "Saved by ") + wr.name, type::bodyMedium, row.w - 48.f), row.x + 40.f,
             row.y + (wr.timeMs > 0 ? 18.f : 27.f), type::bodyMedium, P.colorOnSurface);
        if (wr.timeMs > 0) {
            const std::time_t t = std::time_t(wr.timeMs / 1000);
            std::tm tm{};
            localtime_r(&t, &tm);
            char when[64];
            std::strftime(when, sizeof when, "%e %B %Y, %H:%M", &tm);
            std::string ws = when;
            if (!ws.empty() && ws[0] == ' ') ws.erase(0, 1);
            text(ui_, ws, row.x + 40.f, row.y + 36.f, type::bodySmall, muted);
        }
        ry += appH;
    }
    if (!origin.empty()) {
        const Box row{x + cp - 8.f, ry, inner + 16.f, linkH};
        const bool web = origin.rfind("http://", 0) == 0 || origin.rfind("https://", 0) == 0;
        if (live && web) {
            stateLayer(ui_, "page/doc/origin", row, 12.f, P.colorOnSurface, {.zoomHover = false});
            ui_.tip("page/doc/origin", origin);
        }
        glyph(ui_, web ? "link" : "download", row.x + 20.f, row.cy(), 20, P.primary);
        text(ui_, elided(ui_, "From " + hostOf(origin), type::bodyMedium, row.w - 48.f), row.x + 40.f, row.y + 18.f, type::bodyMedium,
             P.colorOnSurface);
        text(ui_, elided(ui_, origin, type::bodySmall, row.w - 48.f), row.x + 40.f, row.y + 36.f, type::bodySmall, muted);
        if (ref) text(ui_, elided(ui_, "From a page on " + hostOf(referrer), type::bodySmall, inner - 32.f), row.x + 40.f, row.bottom() + 14.f,
                      type::bodySmall, muted);
    }
    return card.h;
}

}  // namespace files
