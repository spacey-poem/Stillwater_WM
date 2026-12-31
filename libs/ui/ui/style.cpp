#include "ui/style.hpp"

#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::ui {

using kit::Palette;

namespace {
using Role = Rgba Palette::*;

// The theme's colours by the names a file calls them (the lock screen themes' names).
const std::pair<const char *, Role> kRoles[] = {
    {"background", &Palette::background}, {"on-background", &Palette::colorOnBackground},
    {"surface", &Palette::surface}, {"surface-dim", &Palette::surfaceDim}, {"surface-bright", &Palette::surfaceBright},
    {"surface-lowest", &Palette::surfaceContainerLowest}, {"surface-low", &Palette::surfaceContainerLow},
    {"surface-container", &Palette::surfaceContainer}, {"surface-high", &Palette::surfaceContainerHigh},
    {"surface-highest", &Palette::surfaceContainerHighest},
    {"on-surface", &Palette::colorOnSurface}, {"on-surface-variant", &Palette::colorOnSurfaceVariant},
    {"inverse-surface", &Palette::inverseSurface}, {"inverse-on-surface", &Palette::inverseOnSurface},
    {"primary", &Palette::primary}, {"on-primary", &Palette::colorOnPrimary},
    {"primary-container", &Palette::primaryContainer}, {"on-primary-container", &Palette::colorOnPrimaryContainer},
    {"secondary", &Palette::secondary}, {"on-secondary", &Palette::colorOnSecondary},
    {"secondary-container", &Palette::secondaryContainer}, {"on-secondary-container", &Palette::colorOnSecondaryContainer},
    {"tertiary", &Palette::tertiary}, {"on-tertiary", &Palette::colorOnTertiary},
    {"tertiary-container", &Palette::tertiaryContainer}, {"on-tertiary-container", &Palette::colorOnTertiaryContainer},
    {"error", &Palette::errorColor}, {"on-error", &Palette::colorOnError},
    {"error-container", &Palette::errorContainer}, {"on-error-container", &Palette::colorOnErrorContainer},
    {"outline", &Palette::outline}, {"outline-variant", &Palette::outlineVariant},
};

Role dangerOf(Role r) {
    if (r == &Palette::primary || r == &Palette::secondary || r == &Palette::tertiary) return &Palette::errorColor;
    if (r == &Palette::colorOnPrimary || r == &Palette::colorOnSecondary || r == &Palette::colorOnTertiary) return &Palette::colorOnError;
    if (r == &Palette::primaryContainer || r == &Palette::secondaryContainer || r == &Palette::tertiaryContainer) return &Palette::errorContainer;
    if (r == &Palette::colorOnPrimaryContainer || r == &Palette::colorOnSecondaryContainer || r == &Palette::colorOnTertiaryContainer)
        return &Palette::colorOnErrorContainer;
    return r;
}

float light(Rgba c) {
    const auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}
float contrast(Rgba a, Rgba b) {
    const float x = light(a), y = light(b);
    return (std::max(x, y) + 0.05f) / (std::min(x, y) + 0.05f);
}
constexpr float kReadable = 3;
}  // namespace

Rgba Style::Colour::of(const Palette &p, bool destructive) const {
    const One &o = by[p.dark ? 1 : 0];
    Rgba c = o.role ? p.*(destructive ? dangerOf(o.role) : o.role) : o.fixed;
    if (o.alpha != 1) c.a *= o.alpha;
    return c;
}

Style::Colours Style::colours(const Look &l, const Palette &p, bool destructive) {
    Colours c;
    c.ground = l.ground.of(p, destructive);
    c.ink = l.ink.of(p, destructive);
    if (l.own) {
        // Nothing of it says so: a button that deletes still doesn't look like the others.
        if (destructive && c.ink == l.ink.of(p) && c.ground == l.ground.of(p)) c.ink = p.errorColor;
        const Rgba under = tint(p.surfaceContainer, c.ground);
        const auto read = [&](Rgba ink) { return contrast(tint(under, ink), under) >= kReadable; };
        const Rgba dark{0, 0, 0, 1}, bright{1, 1, 1, 1};
        const Rgba sure = contrast(p.colorOnSurface, under) >= 4.5f ? p.colorOnSurface : contrast(dark, under) > contrast(bright, under) ? dark : bright;
        if (!read(c.ink)) c.ink = sure;
        c.glyph = l.glyph.none() ? c.ink : l.glyph.of(p, destructive);
        if (!read(c.glyph)) c.glyph = c.ink;
    } else {
        c.glyph = l.glyph.none() ? c.ink : l.glyph.of(p, destructive);
    }
    c.line = l.line.of(p, destructive);
    c.wash = l.wash.none() ? c.ink : l.wash.of(p, destructive);
    c.edge = l.edge.of(p);
    return c;
}

Rgba Style::barGround(const Palette &p, bool focused) const {
    const std::optional<Colour> &c = !focused && titleBar.away ? titleBar.away : titleBar.ground;
    if (!c || c->none()) return p.windowBar;
    const Rgba g = tint(p.windowBar, c->of(p));
    return contrast(p.colorOnSurface, g) >= 4.5f && contrast(p.colorOnSurfaceVariant, g) >= kReadable ? g : p.windowBar;
}

Style::Glass Style::Glass::towards(const Glass &o, float t) const {
    t = std::clamp(t, 0.f, 1.f);
    const auto mix = [t](float a, float b) { return a + (b - a) * t; };
    return {mix(band, o.band), mix(bend, o.bend), mix(curve, o.curve), mix(split, o.split), mix(light, o.light), mix(blur, o.blur),
            mix(brightness, o.brightness), mix(saturation, o.saturation), mix(tint, o.tint)};
}

float Style::Corner::of(float windowRadius, float h) const {
    if (kind == Full) return h / 2;
    return std::min(kind == Shape ? kit::shapeRadius(windowRadius, h) : px, h / 2);
}

Style::Style() {
    using P = Palette;
    icon[Standard].ink = &P::colorOnSurfaceVariant;
    iconOther[Standard].ink = &P::primary;
    icon[Filled].ground = &P::primary, icon[Filled].ink = &P::colorOnPrimary;
    iconOther[Filled].ground = &P::surfaceContainerHighest, iconOther[Filled].ink = &P::primary;
    icon[Tonal].ground = &P::secondaryContainer, icon[Tonal].ink = &P::colorOnSecondaryContainer;
    iconOther[Tonal].ground = &P::surfaceContainerHighest, iconOther[Tonal].ink = &P::colorOnSurfaceVariant;
    icon[Outlined].ink = &P::colorOnSurfaceVariant, icon[Outlined].line = &P::outlineVariant;
    iconOther[Outlined].ground = &P::inverseSurface, iconOther[Outlined].ink = &P::inverseOnSurface;

    pill[PillFilled].ground = &P::primary, pill[PillFilled].ink = &P::colorOnPrimary;
    pill[PillTonal].ground = &P::secondaryContainer, pill[PillTonal].ink = &P::colorOnSecondaryContainer;
    pill[PillOutlined].ink = &P::primary, pill[PillOutlined].line = &P::outline;
    pill[PillText].ink = &P::primary;
    pill[PillElevated].ground = &P::surfaceContainerLow, pill[PillElevated].ink = &P::primary;

    chip.ink = &P::colorOnSurface, chip.glyph = &P::primary, chip.wash = &P::colorOnSurfaceVariant, chip.line = &P::outlineVariant;
    chipOn.ground = &P::secondaryContainer, chipOn.ink = &P::colorOnSecondaryContainer;
    switchOff.ground = &P::surfaceContainerHighest, switchOff.ink = &P::outline, switchOff.line = &P::outline, switchOff.width = 2;
    switchOff.wash = &P::colorOnSurface;
    switchOn.ground = &P::primary, switchOn.ink = &P::colorOnPrimary, switchOn.line = &P::primary, switchOn.width = 2;
    switchOn.wash = &P::primary;
    row.ground = &P::secondaryContainer, row.ink = &P::colorOnSecondaryContainer;
    segments.ground = &P::surfaceContainerHighest, segments.ink = &P::colorOnSurface;
    segment.ground = &P::secondaryContainer, segment.ink = &P::colorOnSecondaryContainer;
    name = "Stillwater", description = "The built-in look: a ripple from the pointer, round buttons.";
}

const Style &Style::builtin() {
    static const Style s;
    return s;
}

namespace style {
namespace {
namespace fs = std::filesystem;
using json::Value;

// A curve from its values at n + 1 even steps and its slopes there (Hermite, as beziers).
std::vector<float> through(const std::vector<float> &y, const std::vector<float> &slope) {
    std::vector<float> c;
    const float h = 1.f / float(y.size() - 1);
    for (size_t i = 0; i + 1 < y.size(); ++i) {
        const float x = float(i) * h, e = i + 2 == y.size() ? 1.f : x + h;
        c.insert(c.end(), {x + h / 3, y[i] + slope[i] * h / 3, e - h / 3, y[i + 1] - slope[i + 1] * h / 3, e, y[i + 1]});
    }
    return c;
}
// A spring let go at 0 that comes to rest at 1 in one unit of time; bounce 0: straight there.
std::vector<float> spring(float bounce) {
    constexpr int n = 32;
    std::vector<float> y, v;
    const float z = 1 - bounce;
    for (int i = 0; i <= n; ++i) {
        const float t = float(i) / n;
        if (z > 0.995f) {
            const float w = 9.2f, e = std::exp(-w * t);
            y.push_back(1 - e * (1 + w * t)), v.push_back(w * w * t * e);
        } else {
            const float w = 6.9f / z, d = w * std::sqrt(1 - z * z), e = std::exp(-6.9f * t);
            y.push_back(1 - e * (std::cos(d * t) + 6.9f / d * std::sin(d * t))), v.push_back(e * w * w / d * std::sin(d * t));
        }
    }
    y.back() = 1, v.back() = 0;
    return through(y, v);
}

// Reads a file's values; the first thing wrong is kept, with where it is.
struct Reading {
    std::string why;
    const Style &was = Style::builtin();

    bool bad(const std::string &at, const std::string &what) {
        if (why.empty()) why = at + ": " + what;
        return false;
    }
    // An object with none but these keys.
    bool object(const Value &v, const std::string &at, std::initializer_list<const char *> keys) {
        if (!v.isObject()) return bad(at, "should be {...}");
        for (const auto &[k, x] : v.o)
            if (std::none_of(keys.begin(), keys.end(), [&](const char *w) { return k == w; })) return bad(at + "." + k.substr(0, 40), "isn't a word a style knows");
        return true;
    }
    void number(const Value &o, const char *key, const std::string &at, float lo, float hi, float &out) {
        const Value *v = o.get(key);
        if (!v) return;
        if (v->kind != Value::Number || !(float(v->n) >= lo && float(v->n) <= hi)) {
            char b[64];
            std::snprintf(b, sizeof b, "should be a number from %g to %g", lo, hi);
            bad(at + "." + key, b);
            return;
        }
        out = float(v->n);
    }
    template <class E> void word(const Value &o, const char *key, const std::string &at, std::initializer_list<std::pair<const char *, E>> words, E &out) {
        const Value *v = o.get(key);
        if (!v) return;
        std::string all;
        for (const auto &[w, e] : words) {
            if (v->kind == Value::String && v->s == w) {
                out = e;
                return;
            }
            all += (all.empty() ? "\"" : ", \"") + std::string(w) + "\"";
        }
        bad(at + "." + key, "should be one of " + all);
    }
    void text(const Value &o, const char *key, size_t most, std::string &out) {
        const Value *v = o.get(key);
        if (!v) return;
        if (v->kind != Value::String || v->s.size() > most) bad(key, "should be a short text");
        else out = v->s;
    }
    void curveName(const Value &o, const char *key, const std::string &at, const Style &s, std::string &out) {
        const Value *v = o.get(key);
        if (!v) return;
        const bool known = v->kind == Value::String && (v->s == "standard" || v->s == "quick" || v->s == "emphasized" || v->s == "fade" || s.motion.count(v->s));
        if (known) out = v->s;
        else bad(at + "." + key, "should be \"standard\", \"quick\", \"emphasized\", \"fade\" or a name from \"motion\"");
    }

    bool one(const Value &v, const std::string &at, Style::One &out) {
        if (v.isObject()) {
            if (!object(v, at, {"color", "alpha"})) return false;
            const Value *c = v.get("color");
            if (!c || c->kind != Value::String) return bad(at + ".color", "should be a colour");
            if (!one(*c, at + ".color", out)) return false;
            number(v, "alpha", at, 0, 1, out.alpha);
            return why.empty();
        }
        if (v.kind != Value::String) return bad(at, "should be a colour");
        out = {};
        if (v.s == "none") return true;
        for (const auto &[n, r] : kRoles)
            if (v.s == n) return out.role = r, true;
        if (v.s.size() == 7 && v.s[0] == '#' && v.s.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos) {
            const long x = std::strtol(v.s.c_str() + 1, nullptr, 16);
            out.fixed = {float(x >> 16 & 255) / 255.f, float(x >> 8 & 255) / 255.f, float(x & 255) / 255.f, 1};
            return true;
        }
        return bad(at, "isn't a colour: a name of the theme's, \"#rrggbb\" or \"none\"");
    }
    void colour(const Value &o, const char *key, const std::string &at, Style::Colour &out) {
        const Value *v = o.get(key);
        if (!v) return;
        const std::string here = at + "." + key;
        if (v->isObject() && (v->get("light") || v->get("dark"))) {
            const Value *l = v->get("light"), *d = v->get("dark");
            if (!object(*v, here, {"light", "dark"})) return;
            if (!l || !d) return void(bad(here, "should have both \"light\" and \"dark\""));
            if (one(*l, here + ".light", out.by[0])) one(*d, here + ".dark", out.by[1]);
        } else if (one(*v, here, out.by[0])) {
            out.by[1] = out.by[0];
        }
    }
    // What a look doesn't say is the built-in one's.
    void look(const Value &v, const std::string &at, Style::Look &out, const char *other = nullptr, Style::Look *second = nullptr) {
        const Style::Look first = out;
        if (!v.isObject()) return void(bad(at, "should be {...}"));
        for (const auto &[k, x] : v.o) {
            static const char *const keys[] = {"ground", "ink", "line", "width", "glyph", "wash", "edge", "hover", "press"};
            if (other && k == other) look(x, at + "." + k, *second);
            else if (std::none_of(std::begin(keys), std::end(keys), [&](const char *w) { return k == w; })) return void(bad(at + "." + k.substr(0, 40), "isn't a word a style knows"));
        }
        colour(v, "ground", at, out.ground), colour(v, "ink", at, out.ink), colour(v, "line", at, out.line);
        colour(v, "glyph", at, out.glyph), colour(v, "wash", at, out.wash), colour(v, "edge", at, out.edge);
        number(v, "width", at, 0, 4, out.width);
        number(v, "hover", at, 0, 0.6f, out.hover), number(v, "press", at, 0, 0.6f, out.press);
        if (why.empty() && out.ink.none()) bad(at + ".ink", "can't be none");
        out.own = !(out == first);
    }
    void glass(const Value &o, const std::string &at, Style::Glass &g) {
        number(o, "band", at, 0, 40, g.band), number(o, "bend", at, 0, 40, g.bend), number(o, "curve", at, 1, 8, g.curve);
        number(o, "split", at, 0, 1, g.split), number(o, "light", at, 0, 4, g.light), number(o, "blur", at, 0.1f, 1, g.blur);
        number(o, "brightness", at, 0.7f, 1.3f, g.brightness), number(o, "saturation", at, 0, 2.5f, g.saturation);
        number(o, "tint", at, 0.3f, 1, g.tint);  // less, and what is under it is read with it
    }
    void menuMove(const Value &o, const char *key, const Style &s, std::string &curve, float &time) {
        const Value *v = o.get(key);
        const std::string at = std::string("menu.") + key;
        if (!v || !object(*v, at, {"curve", "time"})) return;
        if (const Value *c = v->get("curve"); c && c->kind == Value::String && c->s == "hero") curve = "hero";
        else curveName(*v, "curve", at, s, curve);
        number(*v, "time", at, 0, 3, time);
    }
    void corner(const Value &o, const char *key, Style::Corner &out) {
        const Value *v = o.get(key);
        if (!v) return;
        if (v->kind == Value::String && v->s == "full") out = {Style::Corner::Full, 0};
        else if (v->kind == Value::String && v->s == "shape") out = {Style::Corner::Shape, 0};
        else if (v->kind == Value::Number && v->n >= 0 && v->n <= 64) out = {Style::Corner::Px, float(v->n)};
        else bad(std::string("corners.") + key, "should be \"full\", \"shape\" or a number from 0 to 64");
    }
    bool points(const Value &v, const std::string &at, std::vector<float> &out) {
        const size_t n = v.a.size();
        if (!v.isArray() || (n != 4 && (n == 0 || n % 6 || n > 192))) return bad(at, "should be 4 numbers, or 6 a piece (32 at most)");
        out.clear();
        for (const Value &x : v.a) {
            if (x.kind != Value::Number) return bad(at, "should be numbers");
            out.push_back(float(x.n));
        }
        if (n == 4) out.insert(out.end(), {1, 1});
        float px = 0;
        for (size_t i = 0; i < out.size(); i += 6) {
            const float *p = &out[i];
            if (!(p[4] > px && p[0] >= px && p[0] <= p[4] && p[2] >= px && p[2] <= p[4])) return bad(at, "goes back in time");
            for (const float y : {p[1], p[3], p[5]})
                if (!(y >= -1 && y <= 2)) return bad(at, "goes further than from -1 to 2");
            px = p[4];
        }
        if (out[out.size() - 2] != 1 || out.back() != 1) return bad(at, "should end at 1, 1");
        return true;
    }
    void motion(const Value &v, const std::string &at, Motion &m) {
        if (!object(v, at, {"curve", "firm", "bounce", "time", "firm-time"})) return;
        float time = 250, firm = -1;
        number(v, "time", at, 0, 1000, time), number(v, "firm-time", at, 0, 1000, firm);
        if (const Value *b = v.get("bounce")) {
            float bounce = 0;
            number(v, "bounce", at, 0, 0.8f, bounce);
            if (v.get("curve")) bad(at, "has both a curve and a bounce");
            if (!why.empty() || !b) return;
            m.curve = spring(bounce), m.firmCurve = spring(0);
        } else {
            const Value *c = v.get("curve");
            if (!c) return void(bad(at, "should have a \"curve\" or a \"bounce\""));
            if (!points(*c, at + ".curve", m.curve)) return;
            m.firmCurve = m.curve;  // the same, held between its ends
            for (size_t i = 1; i < m.firmCurve.size(); i += 2) m.firmCurve[i] = std::clamp(m.firmCurve[i], 0.f, 1.f);
        }
        if (const Value *f = v.get("firm"); f && !points(*f, at + ".firm", m.firmCurve)) return;
        m.duration = int(time), m.firmDuration = int(firm >= 0 ? firm : time);
    }
};

bool isId(const std::string &s) {
    return !s.empty() && s.size() <= 200 && s[0] != '.' && s[0] != '-' &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'; });
}
std::string bytesOf(const std::string &path) {
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kMost) return {};
    std::ifstream in(path, std::ios::binary);
    std::string s(kMost + 1, 0);
    in.read(s.data(), std::streamsize(s.size()));
    s.resize(size_t(in.gcount()));
    return s;
}
const std::string &shipped() {
    static const std::string dir = [] {
        std::vector<std::string> tried;
#ifdef MYSHELL_DEV_OVERRIDES
        if (const char *v = std::getenv("STILLWATER_STYLES"); v && *v) tried.push_back(v);
#endif
        char self[PATH_MAX];
        if (const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self); n > 0 && n < ssize_t(sizeof self)) {
            const fs::path at = fs::path(std::string(self, size_t(n))).parent_path();
            tried.push_back((at / "../share/stillwater/styles").lexically_normal());
            tried.push_back((at / "../../../share/stillwater/styles").lexically_normal());  // lib/stillwater-core/bin
        }
        tried.insert(tried.end(), {"/usr/local/share/stillwater/styles", "/usr/share/stillwater/styles"});
        std::error_code ec;
        for (const auto &d : tried)
            if (fs::exists(d + "/" + kBuiltin + ".json", ec)) return d;
        return std::string();
    }();
    return dir;
}
std::string ownDir() {
    const std::string base = account::dataHome();
    return base.empty() ? base : base + "/stillwater/styles";
}
std::string packageDir() {
    const std::string base = account::stateHome();
    return base.empty() ? base : base + "/stillwater/package-styles";
}
int64_t mtimeOf(const std::string &path) {
    struct stat st{};
    if (path.empty() || stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

std::mutex g_lock;  // pictures are painted on threads of their own
std::string g_file;
int64_t g_stamp = 0;
std::shared_ptr<const Style> g_style;
}  // namespace

std::shared_ptr<const Style> parse(std::string_view text, std::string *why) {
    Reading r;
    auto s = std::make_shared<Style>();
    const Value v = text.size() > kMost ? Value{} : json::parse(text);
    const auto section = [&](const char *key, std::initializer_list<const char *> keys) -> const Value * {
        const Value *o = r.why.empty() ? v.get(key) : nullptr;
        return o && r.object(*o, key, keys) ? o : nullptr;
    };
    if (!v.isObject()) {
        r.bad("the file", text.size() > kMost ? "is too large" : "isn't JSON");
    } else if (r.object(v, "", {"format", "name", "description", "motion", "states", "hover", "press", "select", "corners", "icon-button", "button", "chip", "switch", "segmented", "row", "menu", "window-buttons", "title-bar"})) {
        if (v.num("format") != 1) r.bad("format", "should be 1");
        s->name.clear(), s->description.clear();
        r.text(v, "name", 80, s->name), r.text(v, "description", 300, s->description);
        if (s->name.empty()) r.bad("name", "should be there");
        if (const Value *o = v.get("motion"); o && r.why.empty()) {
            if (!o->isObject() || o->o.size() > 16) r.bad("motion", "should be {...}, 16 curves at most");
            else
                for (const auto &[k, x] : o->o) {
                    if (!isId(k)) r.bad("motion", "has a name that isn't letters and digits");
                    else r.motion(x, "motion." + k, s->motion[k]);
                }
        }
        if (const Value *o = section("states", {"hover", "focus", "press", "drag", "selected"})) {
            r.number(*o, "hover", "states", 0, 0.6f, s->states.hover);
            r.number(*o, "focus", "states", 0.06f, 0.6f, s->states.focus);  // where the keyboard is has to be seen
            r.number(*o, "press", "states", 0, 0.6f, s->states.press);
            r.number(*o, "drag", "states", 0, 0.6f, s->states.drag);
            r.number(*o, "selected", "states", 0.06f, 0.6f, s->states.selected);
        }
        using H = Style::Hover;
        if (const Value *o = section("hover", {"effect", "from", "follow", "soft", "spot", "base", "line", "scale", "curve", "time", "leave", "leave-curve", "leave-time", "over"})) {
            H &h = s->hover;
            r.word<H::Effect>(*o, "effect", "hover", {{"ripple", H::Ripple}, {"fade", H::Fade}, {"grow", H::Grow}, {"none", H::None}}, h.effect);
            r.word<H::From>(*o, "from", "hover", {{"pointer", H::Pointer}, {"centre", H::Centre}}, h.from);
            r.word<H::Leave>(*o, "leave", "hover", {{"hole", H::Hole}, {"fade", H::Out}, {"back", H::Back}}, h.leave);
            if (const Value *f = o->get("follow")) {
                if (f->kind != Value::Bool) r.bad("hover.follow", "should be true or false");
                h.follow = f->b;
            }
            r.number(*o, "soft", "hover", 0, 1, h.soft), r.number(*o, "over", "hover", 1, 2, h.over);
            r.number(*o, "spot", "hover", 0, 400, h.spot), r.number(*o, "base", "hover", 0, 1, h.base);
            r.number(*o, "line", "hover", 0, 1, h.line), r.number(*o, "scale", "hover", 0.95f, 1.06f, h.scale);
            r.curveName(*o, "curve", "hover", *s, h.curve);
            h.leaveCurve = h.curve;
            r.curveName(*o, "leave-curve", "hover", *s, h.leaveCurve);
            r.number(*o, "time", "hover", 0, 3, h.time);
            h.leaveTime = h.time;
            r.number(*o, "leave-time", "hover", 0, 3, h.leaveTime);
        }
        if (const Value *o = section("press", {"scale", "curve", "time"})) {
            r.number(*o, "scale", "press", 0.9f, 1.05f, s->press.scale);
            r.curveName(*o, "curve", "press", *s, s->press.curve);
            r.number(*o, "time", "press", 0, 3, s->press.time);
        }
        if (const Value *o = section("select", {"effect", "from", "curve", "time"})) {
            using S = Style::Select;
            r.word<S::Effect>(*o, "effect", "select", {{"ripple", S::Ripple}, {"fade", S::Fade}, {"none", S::None}}, s->select.effect);
            r.word<H::From>(*o, "from", "select", {{"pointer", H::Pointer}, {"centre", H::Centre}}, s->select.from);
            r.curveName(*o, "curve", "select", *s, s->select.curve);
            r.number(*o, "time", "select", 0, 3, s->select.time);
        }
        if (const Value *o = section("corners", {"button", "icon-button", "chip", "segmented", "tools"})) {
            r.corner(*o, "button", s->corners.button), r.corner(*o, "icon-button", s->corners.iconButton), r.corner(*o, "chip", s->corners.chip);
            r.corner(*o, "segmented", s->corners.segmented), r.corner(*o, "tools", s->corners.tools);
        }
        if (const Value *o = section("icon-button", {"standard", "filled", "tonal", "outlined"})) {
            const char *const names[] = {"standard", "filled", "tonal", "outlined"};
            for (int i = 0; i < 4; ++i)
                if (const Value *l = o->get(names[i]))
                    r.look(*l, std::string("icon-button.") + names[i], s->icon[i], i == Style::Filled || i == Style::Tonal ? "off" : "on", &s->iconOther[i]);
        }
        if (const Value *o = section("button", {"filled", "tonal", "outlined", "text", "elevated"})) {
            const char *const names[] = {"filled", "tonal", "outlined", "text", "elevated"};
            for (int i = 0; i < 5; ++i)
                if (const Value *l = o->get(names[i])) r.look(*l, std::string("button.") + names[i], s->pill[i]);
        }
        const auto two = [&](const char *key, const char *a, Style::Look &x, const char *b, Style::Look &y) {
            const Value *o = section(key, {a, b});
            if (!o) return;
            if (const Value *l = o->get(a)) r.look(*l, std::string(key) + "." + a, x);
            if (const Value *l = o->get(b)) r.look(*l, std::string(key) + "." + b, y);
        };
        two("chip", "off", s->chip, "on", s->chipOn);
        if (const Value *o = section("switch", {"off", "on", "handle"})) {
            if (const Value *l = o->get("off")) r.look(*l, "switch.off", s->switchOff);
            if (const Value *l = o->get("on")) r.look(*l, "switch.on", s->switchOn);
            r.number(*o, "handle", "switch", 12, 20, s->switchHandle);
        }
        if (const Value *o = section("row", {"chosen"}))
            if (const Value *l = o->get("chosen")) {
                if (r.object(*l, "row.chosen", {"ground", "ink", "edge"})) r.look(*l, "row.chosen", s->row);
            }
        two("segmented", "row", s->segments, "chosen", s->segment);
        if (const Value *o = section("menu", {"effect", "scale", "corner", "open", "close", "glass"})) {
            using M = Style::Menu;
            M &m = s->menu;
            r.word<M::Effect>(*o, "effect", "menu", {{"reveal", M::Reveal}, {"pop", M::Pop}}, m.effect);
            r.number(*o, "scale", "menu", 0.5f, 1, m.scale);
            if (const Value *c = o->get("corner"); c && !(c->kind == Value::String && c->s == "own")) {
                if (c->kind == Value::Number && c->n >= 0 && c->n <= 28) m.corner = float(c->n);
                else r.bad("menu.corner", "should be \"own\" or a number from 0 to 28");
            }
            r.menuMove(*o, "open", *s, m.open, m.openTime), r.menuMove(*o, "close", *s, m.close, m.closeTime);
            if (const Value *g = r.why.empty() ? o->get("glass") : nullptr;
                g && r.object(*g, "menu.glass", {"band", "bend", "curve", "split", "light", "blur", "brightness", "saturation", "tint", "from", "setting"})) {
                Style::Glass at;
                r.glass(*g, "menu.glass", at);
                m.glass = at;
                if (const Value *f = g->get("from"); f && r.object(*f, "menu.glass.from", {"band", "bend", "curve", "split", "light", "blur", "brightness", "saturation", "tint"}))
                    r.glass(*f, "menu.glass.from", at), m.from = at;
                if (const Value *w = g->get("setting")) {
                    if (w->kind != Value::String || !isId(w->s)) r.bad("menu.glass.setting", "should be a setting's key");
                    else m.setting = w->s;
                }
            }
        }
        if (const Value *o = r.why.empty() ? v.get("window-buttons") : nullptr) {
            const char *const at = "window-buttons";
            const Value *place = o->isObject() ? o->get("place") : o;
            if (o->isObject() && r.object(*o, at, {"place", "size", "pitch", "marks", "shapes", "close", "minimize", "maximize", "unfocused"})) {
                Style::WindowButtons &b = s->buttons;
                r.number(*o, "size", at, 10, 28, b.size), r.number(*o, "pitch", at, 20, 40, b.pitch);
                if (r.why.empty() && b.size > b.pitch - 2) r.bad("window-buttons.pitch", "should be 2 more than the size at least");
                r.word<bool>(*o, "marks", at, {{"always", false}, {"hover", true}}, b.marksOnHover);
                r.word<bool>(*o, "shapes", at, {{"icons", false}, {"drawn", true}}, b.drawnMarks);
                const auto look = [&](const char *key, std::optional<Style::Look> &out) {
                    if (const Value *l = r.why.empty() ? o->get(key) : nullptr) {
                        Style::Look x;
                        x.ink = &Palette::colorOnSurface;
                        r.look(*l, std::string(at) + "." + key, x);
                        if (x.ground.none()) r.bad(std::string(at) + "." + key + ".ground", "can't be none");
                        x.own = true, out = x;
                    }
                };
                look("close", b.look[int(winbuttons::Button::Close)]), look("minimize", b.look[int(winbuttons::Button::Minimize)]);
                look("maximize", b.look[int(winbuttons::Button::Maximize)]), look("unfocused", b.away);
            }
            const winbuttons::Layout l = winbuttons::parse(place && place->kind == Value::String ? place->s : std::string());
            if (!place) {
            } else if (place->kind != Value::String || winbuttons::text(l) != place->s) r.bad("window-buttons", "should be the left end's and the right end's, as \"close,minimize,maximize:\", with a close button");
            else s->windowButtons = l;
        }
        if (const Value *o = section("title-bar", {"ground", "unfocused", "line"})) {
            const auto colour = [&](const char *key, std::optional<Style::Colour> &out) {
                if (Style::Colour c; o->get(key)) r.colour(*o, key, "title-bar", c), out = c;
            };
            colour("ground", s->titleBar.ground), colour("unfocused", s->titleBar.away), colour("line", s->titleBar.line);
        }
    }
    if (r.why.empty()) return s;
    if (why) *why = r.why[0] == '.' ? r.why.substr(1) : r.why;
    return nullptr;
}

// A package's id has no '_' in it: the first one is where its style's begins.
std::string packageId(const std::string &package, const std::string &local) { return "ext-" + package + "_" + local; }
bool isPackageId(const std::string &id) { return id.rfind("ext-", 0) == 0; }
std::string packageFile(const std::string &id) {
    const std::string dir = isPackageId(id) && isId(id) ? packageDir() : std::string();
    return dir.empty() ? dir : dir + "/" + id + ".json";
}

std::string pathOf(const std::string &id) {
    if (!isId(id)) return {};
    std::error_code ec;
    if (isPackageId(id)) return fs::is_regular_file(packageFile(id), ec) ? packageFile(id) : std::string();
    for (const std::string &d : {shipped(), ownDir()})
        if (!d.empty() && fs::is_regular_file(d + "/" + id + ".json", ec)) return d + "/" + id + ".json";
    return {};
}

std::vector<Found> all() {
    std::vector<Found> out;
    std::error_code ec;
    for (const int kind : {0, 1, 2}) {
        const bool own = kind == 1, packaged = kind == 2;
        const std::string dir = packaged ? packageDir() : own ? ownDir() : shipped();
        std::vector<Found> here;
        if (!dir.empty())
            for (const auto &e : fs::directory_iterator(dir, ec)) {
                const std::string id = e.path().stem().string();
                if (e.path().extension() != ".json" || !isId(id) || isPackageId(id) != packaged || here.size() >= 100) continue;
                if (std::any_of(out.begin(), out.end(), [&](const Found &f) { return f.id == id; })) continue;
                Found f{id, id, {}, e.path(), own, packaged, {}, nullptr};
                if ((f.style = parse(bytesOf(e.path()), &f.why))) f.name = f.style->name, f.description = f.style->description;
                here.push_back(std::move(f));
            }
        std::sort(here.begin(), here.end(), [](const Found &a, const Found &b) { return (a.id != kBuiltin) != (b.id != kBuiltin) ? a.id == kBuiltin : a.name < b.name; });
        out.insert(out.end(), here.begin(), here.end());
    }
    return out;
}

std::shared_ptr<const Style> load(const std::string &id) {
    const bool own = !id.empty() && id != kBuiltin;
    std::string path = own ? pathOf(id) : std::string();
    // Not there (yet): watched where a person's own would be.
    if (own && path.empty() && isId(id)) path = isPackageId(id) ? packageFile(id) : ownDir() + "/" + id + ".json";
    const int64_t at = mtimeOf(path);
    std::lock_guard hold(g_lock);
    if (path == g_file && at == g_stamp) return g_style;
    g_file = path, g_stamp = at, g_style = nullptr;
    if (!own) return nullptr;
    std::string why = "there is no such one";
    if (at) g_style = parse(bytesOf(path), &why);
    if (!g_style) std::fprintf(stderr, "style %.64s: %s; the built-in one is used\n", id.c_str(), why.c_str());
    return g_style;
}

std::string file() {
    std::lock_guard hold(g_lock);
    return g_file;
}
int64_t stamp() { return mtimeOf(file()); }

}  // namespace style

}  // namespace stillwater::ui
