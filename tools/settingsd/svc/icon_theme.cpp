// icon_theme: ephemeral session icon theme in $XDG_RUNTIME_DIR/stillwater-xdg/icons.
// Generates 4-rounded-corner file mimetype SVGs and folder-variant SVGs with
// baked Material Symbols glyph <path>s, and switches org.gnome.desktop.interface
// icon-theme across A/B generations (Stillwater-0 / Stillwater-1) so running
// GTK/Electron/portal apps reload icons live when theme settings change.
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include "util/icon_theme_spec.hpp"
#include "util/json.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <hb-ft.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

extern char **environ;

namespace settingsd {
namespace {

namespace fs = std::filesystem;

std::string findIconFont() {
    if (const char *env = std::getenv("STILLWATER_ICON_FONT"); env && *env) {
        std::error_code ec;
        if (fs::is_regular_file(env, ec)) return env;
    }
    const char *home = std::getenv("HOME");
    std::vector<std::string> cands = {
        "/usr/local/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf",
        "/usr/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf",
        "/usr/local/share/telemetry-service/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf",
        "/usr/share/telemetry-service/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf",
    };
    if (home && *home) {
        cands.push_back(std::string(home) + "/Workspace/qtwayland_compositor/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf");
    }
    for (const auto &p : cands) {
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) return p;
    }
    return {};
}

std::string hexStr(uint32_t rgb) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "#%06x", rgb & 0xffffffu);
    return buf;
}

uint32_t darkenRgb(uint32_t rgb, float amount = 0.62f) {
    const float r0 = float((rgb >> 16) & 0xff), g0 = float((rgb >> 8) & 0xff), b0 = float(rgb & 0xff);
    const float r1 = 15.f, g1 = 20.f, b1 = 25.f;
    const auto mixC = [&](float a, float b) {
        return uint32_t(std::clamp(std::round(a + (b - a) * amount), 0.f, 255.f));
    };
    return (mixC(r0, r1) << 16) | (mixC(g0, g1) << 8) | mixC(b0, b1);
}

struct PathBuild {
    std::string d;
    double scale = 1.0;
    double tx = 0.0;
    double ty = 0.0;

    void appendCoord(double x, double y) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.2f %.2f", tx + x * scale, ty - y * scale);
        d += buf;
    }
};

int ftMoveTo(const FT_Vector *to, void *user) {
    auto *pb = static_cast<PathBuild *>(user);
    pb->d += 'M';
    pb->appendCoord(double(to->x), double(to->y));
    return 0;
}

int ftLineTo(const FT_Vector *to, void *user) {
    auto *pb = static_cast<PathBuild *>(user);
    pb->d += 'L';
    pb->appendCoord(double(to->x), double(to->y));
    return 0;
}

int ftConicTo(const FT_Vector *ctrl, const FT_Vector *to, void *user) {
    auto *pb = static_cast<PathBuild *>(user);
    pb->d += 'Q';
    pb->appendCoord(double(ctrl->x), double(ctrl->y));
    pb->d += ' ';
    pb->appendCoord(double(to->x), double(to->y));
    return 0;
}

int ftCubicTo(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user) {
    auto *pb = static_cast<PathBuild *>(user);
    pb->d += 'C';
    pb->appendCoord(double(c1->x), double(c1->y));
    pb->d += ' ';
    pb->appendCoord(double(c2->x), double(c2->y));
    pb->d += ' ';
    pb->appendCoord(double(to->x), double(to->y));
    return 0;
}

class GlyphBaker {
public:
    ~GlyphBaker() { reset(); }

    bool load(const std::string &fontPath) {
        if (fontPath == loadedPath_ && face_) return true;
        reset();
        loadedPath_ = fontPath;
        if (fontPath.empty()) return false;
        if (FT_Init_FreeType(&ft_) != 0) return false;
        if (FT_New_Face(ft_, fontPath.c_str(), 0, &face_) != 0) {
            reset();
            return false;
        }
        hbFont_ = hb_ft_font_create_referenced(face_);
        if (!hbFont_) {
            reset();
            return false;
        }
        hb_variation_t vars[2] = {
            {HB_TAG('F', 'I', 'L', 'L'), 1.0f},
            {HB_TAG('w', 'g', 'h', 't'), 400.0f},
        };
        hb_font_set_variations(hbFont_, vars, 2);
        return true;
    }

    // Returns SVG path `d` centered at (cx, cy) scaled to `pxSize`.
    std::string svgPath(const std::string &glyphName, double cx, double cy, double pxSize) {
        if (!face_ || !hbFont_ || glyphName.empty()) return {};
        const std::string key = glyphName + "@" + std::to_string(int(std::round(cx * 10))) + "," +
                                std::to_string(int(std::round(cy * 10))) + "," + std::to_string(int(std::round(pxSize * 10)));
        if (auto it = cache_.find(key); it != cache_.end()) return it->second;

        hb_buffer_t *buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, glyphName.c_str(), int(glyphName.size()), 0, int(glyphName.size()));
        hb_buffer_guess_segment_properties(buf);
        hb_shape(hbFont_, buf, nullptr, 0);
        unsigned int count = 0;
        hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &count);
        std::string result;
        if (count == 1 && info[0].codepoint != 0) {
            if (FT_Load_Glyph(face_, info[0].codepoint, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) == 0 &&
                face_->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
                FT_BBox bbox{};
                FT_Outline_Get_CBox(&face_->glyph->outline, &bbox);
                const double upem = face_->units_per_EM > 0 ? double(face_->units_per_EM) : 1000.0;
                const double scale = pxSize / upem;
                const double gx = 0.5 * (double(bbox.xMin) + double(bbox.xMax));
                const double gy = 0.5 * (double(bbox.yMin) + double(bbox.yMax));

                PathBuild pb;
                pb.scale = scale;
                pb.tx = cx - gx * scale;
                pb.ty = cy + gy * scale;
                FT_Outline_Funcs funcs{};
                funcs.move_to = ftMoveTo;
                funcs.line_to = ftLineTo;
                funcs.conic_to = ftConicTo;
                funcs.cubic_to = ftCubicTo;
                FT_Outline_Decompose(&face_->glyph->outline, &funcs, &pb);
                result = std::move(pb.d);
            }
        }
        hb_buffer_destroy(buf);
        cache_[key] = result;
        return result;
    }

    void clearCache() { cache_.clear(); }

private:
    void reset() {
        cache_.clear();
        if (hbFont_) { hb_font_destroy(hbFont_); hbFont_ = nullptr; }
        if (face_) { FT_Done_Face(face_); face_ = nullptr; }
        if (ft_) { FT_Done_FreeType(ft_); ft_ = nullptr; }
    }

    FT_Library ft_ = nullptr;
    FT_Face face_ = nullptr;
    hb_font_t *hbFont_ = nullptr;
    std::string loadedPath_;
    std::unordered_map<std::string, std::string> cache_;
};

void spawnDetached(const char *prog, const char *const argv[]) {
    pid_t pid = 0;
    if (posix_spawnp(&pid, prog, nullptr, nullptr, const_cast<char *const *>(argv), environ) == 0) {
        // Reaped by SIGCHLD / init; Daemon::setupSignals ignores or reaps children.
    }
}

class IconTheme : public Service {
public:
    explicit IconTheme(Daemon &d) : Service(d) {}
    const char *name() const override { return "icon_theme"; }

    void start() override {
        const char *rt = std::getenv("XDG_RUNTIME_DIR");
        if (!rt || !*rt) return;
        iconsRoot_ = (fs::path(rt) / "stillwater-xdg" / "icons").string();
        fontPath_ = findIconFont();
        rebuild();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj()
            .str("theme", activeTheme_)
            .str("dir", iconsRoot_)
            .str("font", fontPath_)
            .num("cornerRadius", cornerRadius_)
            .num("fileIcons", fileCount_)
            .num("folderIcons", folderCount_)
            .endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &arg, std::string &reply, std::string &err) override {
        if (verb == "rebuild") {
            rebuild();
            reply = state();
            return true;
        }
        if (verb == "set") {
            auto doc = stillwater::json::parse(arg);
            if (!doc.isObject()) { err = "expected JSON object"; return false; }
            if (auto *r = doc.get("cornerRadius"); r && r->kind == stillwater::json::Value::Number) {
                cornerRadius_ = std::clamp(float(r->n), 0.f, 22.f);
            }
            if (auto *f = doc.get("font"); f && f->kind == stillwater::json::Value::String && !f->s.empty()) {
                std::error_code ec;
                if (fs::is_regular_file(f->s, ec)) {
                    fontPath_ = f->s;
                    baker_.clearCache();
                }
            }
            rebuild();
            reply = state();
            return true;
        }
        err = "unknown verb";
        return false;
    }

private:
    void rebuild() {
        if (iconsRoot_.empty()) return;
        baker_.load(fontPath_);

        const int nextGen = gen_ + 1;
        const std::string themeName = "Stillwater-" + std::to_string(nextGen);
        const fs::path themeDir = fs::path(iconsRoot_) / themeName;
        const fs::path mimeDir = themeDir / "mimetypes" / "scalable";
        const fs::path placesDir = themeDir / "places" / "scalable";

        std::error_code ec;
        fs::remove_all(themeDir, ec);
        fs::create_directories(mimeDir, ec);
        fs::create_directories(placesDir, ec);
        if (ec) return;

        // 1. index.theme
        const std::string indexText =
            "[Icon Theme]\n"
            "Name=Stillwater\n"
            "Comment=Ephemeral Stillwater session icon theme\n"
            "Inherits=Adwaita,hicolor\n"
            "Example=folder\n"
            "Directories=mimetypes/scalable,places/scalable\n\n"
            "[mimetypes/scalable]\n"
            "Context=MimeTypes\n"
            "Size=64\n"
            "MinSize=16\n"
            "MaxSize=512\n"
            "Type=Scalable\n\n"
            "[places/scalable]\n"
            "Context=Places\n"
            "Size=48\n"
            "MinSize=16\n"
            "MaxSize=512\n"
            "Type=Scalable\n";
        writeAtomic((themeDir / "index.theme").string(), indexText);

        // 2. File mimetype SVGs (4 rounded corners + gradient + baked Material glyph)
        fileCount_ = 0;
        for (const auto &st : stillwater::icons::fileIconStyles()) {
            const std::string d = baker_.svgPath(st.glyph, 32.0, 32.0, 28.0);
            const std::string top = hexStr(st.topRgb);
            const std::string bot = hexStr(st.bottomRgb);
            const std::string fg = hexStr(darkenRgb(st.bottomRgb));
            char svg[4096];
            std::snprintf(
                svg, sizeof svg,
                "<svg viewBox=\"0 0 64 64\" xmlns=\"http://www.w3.org/2000/svg\">\n"
                "  <defs>\n"
                "    <linearGradient id=\"g\" x1=\"0\" y1=\"0\" x2=\"0\" y2=\"1\">\n"
                "      <stop offset=\"0\" stop-color=\"%s\"/>\n"
                "      <stop offset=\"1\" stop-color=\"%s\"/>\n"
                "    </linearGradient>\n"
                "  </defs>\n"
                "  <rect x=\"10\" y=\"2\" width=\"44\" height=\"60\" rx=\"%.2f\" ry=\"%.2f\" fill=\"url(#g)\"/>\n"
                "  <path d=\"%s\" fill=\"%s\" fill-opacity=\"0.88\"/>\n"
                "</svg>\n",
                top.c_str(), bot.c_str(), double(cornerRadius_), double(cornerRadius_),
                d.c_str(), fg.c_str());

            const std::string fileName = std::string(st.name) + ".svg";
            writeAtomic((mimeDir / fileName).string(), svg);
            ++fileCount_;
            if (st.aliases) {
                for (const char *const *a = st.aliases; *a; ++a) {
                    fs::create_symlink(fileName, mimeDir / (std::string(*a) + ".svg"), ec);
                }
            }
        }

        // 3. Base folder + special folder variant SVGs
        writeAtomic((placesDir / "folder.svg").string(), stillwater::icons::folderSvg());
        fs::create_symlink("folder.svg", placesDir / "inode-directory.svg", ec);

        folderCount_ = 1;
        for (const auto &ft : stillwater::icons::folderIconStyles()) {
            const std::string d = baker_.svgPath(ft.glyph, 32.0, 34.56, 26.88);
            const std::string svg = stillwater::icons::folderSvg(
                d.empty() ? std::string() : " <path d=\"" + d + "\" fill=\"#2e3d45\" fill-opacity=\"0.85\"/>\n");
            const std::string fileName = std::string(ft.name) + ".svg";
            writeAtomic((placesDir / fileName).string(), svg);
            ++folderCount_;
            if (ft.aliases) {
                for (const char *const *a = ft.aliases; *a; ++a) {
                    fs::create_symlink(fileName, placesDir / (std::string(*a) + ".svg"), ec);
                }
            }
        }

        // 4. Switch gsettings icon-theme to the new generation so running apps reload live.
        const char *const argv[] = {"gsettings", "set", "org.gnome.desktop.interface", "icon-theme", themeName.c_str(), nullptr};
        spawnDetached("gsettings", argv);

        if (!activeTheme_.empty() && activeTheme_ != themeName) {
            fs::remove_all(fs::path(iconsRoot_) / activeTheme_, ec);
        }
        gen_ = nextGen;
        activeTheme_ = themeName;
        changed();
    }

    std::string iconsRoot_;
    std::string fontPath_;
    std::string activeTheme_;
    float cornerRadius_ = 7.68f;  // 0.12 * 64
    int gen_ = 0;
    int fileCount_ = 0;
    int folderCount_ = 0;
    GlyphBaker baker_;
};

}  // namespace

std::unique_ptr<Service> makeIconTheme(Daemon &d) { return std::make_unique<IconTheme>(d); }

}  // namespace settingsd
