// Third-party plugin packages in Settings (docs/plugins.md, phase 5): the "Installed plugins" list
// on the Plugins page, one plugin's details, and the pages a plugin declares with
// `settingsPages[].from = "schema"`, drawn here from its `settings` declarations.
//
// Settings runs no plugin code. It writes the files the interface layer watches:
//   plugins.json            on/off and what was granted (the interface layer loads, reloads, drops)
//   plugins/<id>.json       the plugin's settings (the interface layer sends setting-changed)
// and reads plugin-status.json (running or why not, log lines, command keys) that it writes back.
//
// Event ids:
//   pkg/sw/<id>  pkg/row/<id>  pkg/consent/ok/<id>  pkg/consent/cancel  pkg/back
//   pkg/perm/<id>/<perm>  pkg/open/<page id>  pkg/style/<style id>  pkg/clear/<id>  pkg/remove/<id>  pkg/unupdate/<id>
//   pkg/credit/{source | license}/<id>/<number>
//   pkg/dl/{get | cancel | remove | source | license}/<id>/<download id>
//   pkgset/<id>/<key>/{sw | seg/<v> | radio/<v> | slider | dec | inc | text}  pkgreset/<id>
//
// The content scrolls with the rest of the page (content.cpp), whose offset is kit::pixelOffset:
// never translate anything here by a raw scroll value (text would jitter against its cards).
#include "app.hpp"

#include "plugins/image.hpp"
#include "plugins/preview.hpp"
#include "plugins/signature.hpp"
#include "pointer_prefs.hpp"
#include "services/launcher.hpp"
#include "util/i18n.hpp"
#include "util/qsettings_ini.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace settings {
using namespace kit;
namespace plugins = stillwater::plugins;
namespace fs = std::filesystem;
using stillwater::svc::monoMs;

namespace {

std::string dashes(std::string s) {
    std::replace(s.begin(), s.end(), '.', '-');
    return s;
}
std::string pageIdFor(const std::string &pkg, const std::string &page) { return "pkg-" + dashes(pkg) + "-" + page; }
std::string barStyleIdFor(const std::string &pkg, const std::string &style) { return "ext-" + dashes(pkg) + "-" + style; }

// A manifest icon: a kit glyph name, or "assets/<file>.svg" (drawn as the default glyph here).
std::string glyphOf(const std::string &icon, const char *fallback = "extension") {
    return icon.empty() || icon.rfind("assets/", 0) == 0 ? fallback : icon;
}
// A bar shortcut's or button's icon, as the bar draws it: its glyph, or its picture in the package.
std::string barGlyphOf(const plugins::Package &p, const std::string &icon) {
    if (icon.rfind("assets/", 0) == 0) {
        std::string f = plugins::iconFile(p.dir, icon);
        return f.empty() ? "widgets" : f;
    }
    return glyphOf(icon, "widgets");
}
// The asset's SVG for the sidebar ("" when it isn't one, or is unsafe: the same rules as .so pages).
std::string svgOf(const plugins::Package &p, const std::string &icon) {
    if (icon.rfind("assets/", 0) != 0 || icon.find("..") != std::string::npos) return {};
    std::string s;
    if (!plugins::readFile(p.dir + "/" + icon, s, 65536)) return {};
    const size_t i = s.find_first_not_of(" \t\r\n");
    if (i == std::string::npos || s.compare(i, 4, "<svg") != 0) return {};
    if (s.find("<!DOCTYPE") != std::string::npos || s.find("<!ENTITY") != std::string::npos) return {};
    return s;
}

// A confined plugin (plugins::confined): why it may see so much.
constexpr const char *kPrivateLine = "Private: it can see what is listed here, and has no way to send it anywhere by itself";
constexpr const char *kPrivateIme = "Private: it sees what you type and surrounding text, and can keep some of it, but can't send it anywhere";
constexpr const char *kPrivateCorrector = "Private: it sees the words you type, and can't save them or send them anywhere";
constexpr const char *kPrivateSpatial = "Private: it hears what your apps play, and can't save it or send it anywhere";
const char *privateLine(const plugins::Manifest &m) {
    if (plugins::hasImePart(m)) return kPrivateIme;
    if (plugins::hasCorrector(m)) return kPrivateCorrector;
    if (plugins::hasSpatial(m)) return kPrivateSpatial;
    return kPrivateLine;
}

// What a permission to reach something is for: the hosts of net, the servers of sockets.
std::vector<std::string> reachLines(uint32_t bit, const plugins::Manifest &m) {
    std::vector<std::string> out;
    if (bit == plugins::PermNet)
        for (const auto &r : m.net) out.push_back(plugins::netRuleLabel(r));
    if (bit == plugins::PermSockets)
        for (const auto &e : m.endpoints) out.push_back(plugins::endpointLabel(e));
    return out;
}
// What each permission lets a plugin do, in words (shared with the installer: plugins/package.hpp).
// A permission's second line: for net, the hosts themselves (what the person approves).
std::string permLine(uint32_t bit, const plugins::Manifest &m) {
    if (bit == plugins::PermBackground && m.background) return plugins::backgroundLine(m.background);
    if (bit != plugins::PermNet && bit != plugins::PermSockets) return plugins::permDetail(bit);
    std::string out;
    for (const auto &l : reachLines(bit, m)) out += (out.empty() ? "" : ", ") + l;
    return out.empty() ? "None listed" : out;
}
std::vector<uint32_t> permBits(uint32_t perms) {
    std::vector<uint32_t> out;
    for (uint32_t b = 1; b && b <= plugins::PermLast; b <<= 1)
        if (perms & b) out.push_back(b);
    return out;
}

std::string sizeText(uint64_t bytes) {
    char buf[32];
    if (bytes < 1024) std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f KB", bytes / 1024.0);
    else std::snprintf(buf, sizeof buf, "%.1f MB", bytes / (1024.0 * 1024.0));
    return buf;
}
std::string numberText(double v, bool integer, const std::string &unit) {
    char buf[48];
    if (integer) std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(std::llround(v)));
    else std::snprintf(buf, sizeof buf, "%.4g", v);
    return unit.empty() ? std::string(buf) : std::string(buf) + " " + unit;
}

int64_t stampOf(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

// "pkgset/<pkg>/<key>/<rest>" -> pkg, key, rest.
bool splitSetting(const std::string &tail, std::string &pkg, std::string &key, std::string &rest) {
    const size_t a = tail.find('/');
    if (a == std::string::npos) return false;
    const size_t b = tail.find('/', a + 1);
    pkg = tail.substr(0, a);
    key = tail.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
    rest = b == std::string::npos ? "" : tail.substr(b + 1);
    return !pkg.empty() && !key.empty();
}

// One line to myshell-wm.sock, no answer awaited.
void wmSendLine(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return;
    sendLine(fd, line + "\n");
    ::close(fd);
}

// The settings group a page asks for, else Apps & accounts (beside the Plugins page).
std::string groupFor(const std::string &want) {
    for (const auto &g : groups())
        if (g.id == canonicalGroup(want)) return g.id;
    return "accounts";
}

}  // namespace

// A package's style: the system's own card asks (glue/package_style_glue.cpp).
void App::styleAsk(const std::string &id) { wmSendLine("STYLE_ASK " + id); }

// ---- state ----------------------------------------------------------------------------------

const plugins::Package *App::pkgFind(const std::string &id) const {
    for (const auto &p : pkgs_)
        if (p.manifest.id == id) return &p;
    return nullptr;
}

plugins::SettingsStore *App::pkgStore(const std::string &id) {
    auto it = pkgSettings_.find(id);
    if (it != pkgSettings_.end()) return it->second.get();
    const auto *p = pkgFind(id);
    if (!p || !p->error.empty() || p->manifest.settings.empty()) return nullptr;
    auto store = std::make_unique<plugins::SettingsStore>(p->manifest, plugins::settingsPath(id));
    store->load();
    return (pkgSettings_[id] = std::move(store)).get();
}

void App::pkgRefresh(bool force) {
    // What changed: the enabled list, the status file, a package folder.
    std::string stamp = std::to_string(stampOf(plugins::enabledPath())) + "/" + std::to_string(stampOf(plugins::statusPath()));
    for (const auto &root : plugins::packageRoots()) {
        stamp += "/" + std::to_string(stampOf(root));
        std::error_code ec;
        for (const auto &e : fs::directory_iterator(root, ec)) stamp += ":" + std::to_string(stampOf(e.path().string() + "/manifest.json"));
    }
    // The person's package images (~/Applications/*.swapp, ~/Plugins/*.swplugin).
    for (const auto &folder : plugins::image::folders()) {
        stamp += "/" + std::to_string(stampOf(folder));
        std::error_code ec;
        for (const auto &e : fs::directory_iterator(folder, ec))
            if (plugins::image::kindOf(e.path().string()) != plugins::image::Kind::None)
                stamp += ":" + e.path().filename().string() + "@" + std::to_string(stampOf(e.path().string()));
    }
    if (!force && stamp == pkgStamp_) {
        for (auto &[id, store] : pkgSettings_) store->load();  // edited by hand or another Settings
        return;
    }
    pkgStamp_ = stamp;
    pkgSettings_.clear();  // each store points at its manifest in pkgs_
    pkgs_ = plugins::discover();
    pkgEnabled_.load();
    pkgStatus_ = plugins::readStatus();
    if (!pkgDetail_.empty() && !pkgFind(pkgDetail_)) pkgDetail_.clear();
    if (!pkgConsent_.empty() && !pkgFind(pkgConsent_)) pkgConsent_.clear();

    // Pages: those of the enabled plugins, in the group each asks for.
    std::map<std::string, PkgPage> want;
    for (const auto &p : pkgs_) {
        if (!p.error.empty() || !pkgEnabled_.enabled(p.manifest.id)) continue;
        for (const auto &d : p.manifest.settingsPages) want[pageIdFor(p.manifest.id, d.id)] = {p.manifest.id, d};
    }
    bool same = want.size() == pkgPages_.size();
    for (auto a = want.begin(), b = pkgPages_.begin(); same && a != want.end(); ++a, ++b)
        same = a->first == b->first && a->second.decl.title == b->second.decl.title && a->second.decl.group == b->second.decl.group &&
               a->second.decl.icon == b->second.decl.icon;
    if (same) {
        pkgPages_ = std::move(want);
        dirty_ = true;
        return;
    }
    // The registry moves pages around: page_ points into it, so find the page again by its id.
    const std::string current = page_ ? page_->id : std::string();
    for (const auto &[id, _] : pkgPages_) unregisterPluginPage(id);
    pkgPages_ = std::move(want);
    for (const auto &[id, pg] : pkgPages_) {
        const auto *p = pkgFind(pg.pkg);
        Page page;
        page.id = id;
        page.title = pg.decl.title;
        page.icon = glyphOf(pg.decl.icon);
        page.iconSvg = svgOf(*p, pg.decl.icon);
        page.subtitle = "From " + p->manifest.name;
        page.ported = true;
        page.order = 500;
        std::string keywords = "plugin " + p->manifest.name + " " + pg.decl.title;
        for (const auto &s : p->manifest.settings) keywords += " " + s.title + " " + s.key;
        page.sections = {{id, pg.decl.title, keywords}};
        registerPluginPage(groupFor(pg.decl.group), std::move(page));
    }
    if (!current.empty()) {
        if (const auto dest = resolve(current)) page_ = dest.page;
        else {
            page_ = nullptr;  // its plugin was turned off: back to the list
            navigate("plugins", false);
        }
    }
    dirty_ = true;
}

void App::pkgSetEnabled(const std::string &id, bool on, uint32_t perms) {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: plugin state not changed."});
        return;
    }
    pkgEnabled_.load();  // someone else may have changed it
    if (on) {
        const auto *pk = pkgFind(id);
        if (pk) pkgEnabled_.enable(pk->manifest, perms);  // the hosts and servers the consent card listed
        else pkgEnabled_.enable(id, perms);
        std::vector<std::string> acts;  // and its Files menu entries, which the card listed too
        if (pk)
            for (const auto &a : pk->manifest.fileActions) acts.push_back(a.id);
        pkgEnabled_.setFileActions(id, std::move(acts));
        if (pk && !pk->image.empty() && !pk->publisher.empty()) pkgEnabled_.setPublisher(id, pk->publisher);
    } else {
        pkgEnabled_.disable(id);
    }
    if (!pkgEnabled_.save()) {
        notify({Notice::Error, "Could not write " + plugins::enabledPath()});
        return;
    }
    const auto *p = pkgFind(id);
    const std::string name = p ? p->manifest.name : id;
    notify({Notice::Success, on ? name + " is on" : name + " is off"});
    pkgRefresh(true);
}

// The value being shown: a slider's drag, else the stored value (else the default).
std::optional<plugins::Value> App::pkgValue(const std::string &id, const plugins::SettingDecl &d) {
    auto *store = pkgStore(id);
    if (!store) return std::nullopt;
    auto v = store->get(d.key);
    if (auto it = pkgDrag_.find(id + "/" + d.key); it != pkgDrag_.end() && v) {
        if (v->kind == plugins::Value::Integer) v->i = std::llround(it->second);
        else v->n = it->second;
    }
    return v;
}

void App::pkgStoreValue(const std::string &id, const std::string &key, const plugins::Value &v) {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: no setting was changed."});
        return;
    }
    auto *store = pkgStore(id);
    if (!store) return;
    if (const std::string why = store->set(key, v); !why.empty()) notify({Notice::Error, why});
    dirty_ = true;
}

// ---- the Plugins page: installed plugins ----------------------------------------------------

std::string App::pkgStateText(const plugins::Package &p) const {
    if (!p.error.empty()) return p.error;
    const auto &id = p.manifest.id;
    if (!pkgEnabled_.enabled(id)) return stillwater::i18n::tr("settings.pkg.state.off", "Off");
    if (p.manifest.permissions & ~pkgEnabled_.granted(id)) return stillwater::i18n::tr("settings.pkg.state.asks", "Waits for your permission");
    const auto it = pkgStatus_.find(id);
    if (it == pkgStatus_.end() || it->second.state == "asleep") return stillwater::i18n::tr("settings.pkg.state.on", "On");  // (a bar not in use)
    if (it->second.state == "running") return stillwater::i18n::tr("settings.pkg.state.running", "Running");
    if (it->second.state == "loading") return stillwater::i18n::tr("settings.pkg.state.starting", "Starting");
    const std::string stopped = stillwater::i18n::tr("settings.pkg.state.stopped", "Stopped");
    return it->second.error.empty() ? stopped : stopped + ": " + it->second.error;
}

void App::pkgList(float x, float &y, float w) {
    const auto &P = ui_.pal();
    section("plugins/installed", stillwater::i18n::tr("settings.pkg.installed", "Installed plugins"), x, y, w);
    if (pkgs_.empty()) {
        card({x, y, w, 64.f});
        row("pkg/none", stillwater::i18n::tr("settings.pkg.none", "No plugins installed"),
            stillwater::i18n::tr("settings.pkg.noneSub", "Put a plugin's folder in ~/.local/share/stillwater/plugins"), "extension", x, y, w);
        y += 24.f;
        return;
    }
    // Rows are 72 high; the consent card under a row adds its own height.
    const float rowH = 72.f;
    const auto consentH = [&](const plugins::Package &p) {
        size_t more = 0;  // lines beyond each permission's first
        for (uint32_t bit : permBits(p.manifest.permissions))
            if (const size_t n = reachLines(bit, p.manifest).size(); n > 1) more += n - 1;
        return 88.f + (plugins::confined(p) ? 24.f : 0.f) + 48.f * float(permBits(p.manifest.permissions).size() + p.manifest.fileActions.size() + (plugins::hasImePart(p.manifest) ? 1 : 0) + (plugins::hasCorrector(p.manifest) ? 1 : 0) + (plugins::hasSpatial(p.manifest) ? 1 : 0)) + 18.f * float(more);
    };
    float total = 0;
    for (const auto &p : pkgs_) total += rowH + (pkgConsent_ == p.manifest.id ? consentH(p) : 0.f);
    card({x, y, w, total});
    for (size_t i = 0; i < pkgs_.size(); ++i) {
        const auto &p = pkgs_[i];
        const auto &m = p.manifest;
        const bool bad = !p.error.empty();
        const bool on = !bad && pkgEnabled_.enabled(m.id);
        if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        std::string sub = bad ? p.error : "v" + m.version + (m.author.empty() ? "" : " · " + m.author) + " · " + pkgStateText(p);
        if (!bad && !m.warnings.empty()) sub += " · " + std::to_string(m.warnings.size()) + (m.warnings.size() == 1 ? " problem" : " problems");
        const bool asks = on && pkgConsent_ != m.id && (m.permissions & ~pkgEnabled_.granted(m.id));
        const PillSpec ask{.text = "Allow...", .variant = PillVariant::Filled, .compact = true, .enabled = !readOnly_};
        const float askW = asks ? pillWidth(ui_, ask) : 0.f;
        const Box slot = listRow(ui_, "pkg/row/" + m.id, {x + 4, y + 4, w - 8, rowH - 8}, {
            .icon = bad ? "warning" : "",
            .text = m.name.empty() ? m.id : m.name,
            .supportingText = sub,
            .leftPadding = bad ? space3 : plugins::preview::kRowLead,
            .trailingWidth = bad ? 0.f : kSwitchW + (asks ? askW + 12 : 0.f),
            .flags = bad ? kNoHover : kClick,
        });
        if (!bad) plugins::preview::tile(ui_, plugins::preview::rowSquare({x + 4, y + 4, w - 8, rowH - 8}), m, p.dir);
        if (!bad)
            toggleSwitch(ui_, "pkg/sw/" + m.id, slot.right() - kSwitchW, slot.cy() - kSwitchH / 2.f, on || pkgConsent_ == m.id, !readOnly_, true);
        // On, but not given all it asks for (an update asks for more): the way to what it asks.
        if (asks) pillButton(ui_, "pkg/ask/" + m.id, slot.right() - kSwitchW - 12 - askW, slot.cy() - pillHeight(ask) / 2.f, ask);
        y += rowH;
        if (pkgConsent_ != m.id) continue;
        // Turning it on: what it asks for, before anything runs.
        const float cx = x + 16, cw = w - 32;
        rect(ui_, {cx, y, cw, consentH(p) - 12}, radiusSm, P.surfaceContainerHigh);
        label(ui_, "Allow " + (m.name.empty() ? m.id : m.name) + " to:", {cx + 16, y + 8, cw - 32, 28}, type::titleSmall, P.colorOnSurface);
        float py = y + 40;
        if (plugins::confined(p)) {
            label(ui_, privateLine(m), {cx + 16, y + 34, cw - 32, 20}, type::bodySmall, P.colorOnSurfaceVariant);
            py += 24;
        }
        for (uint32_t bit : permBits(m.permissions)) {
            glyph(ui_, "check_circle", cx + 28, py + 20, 20, P.primary);
            label(ui_, plugins::permTitle(bit), {cx + 48, py + 2, cw - 64, 20}, type::bodyMedium, P.colorOnSurface);
            if (const auto reach = reachLines(bit, m); !reach.empty()) {  // each host on its own line: what is approved
                for (size_t h = 0; h < reach.size(); ++h)
                    label(ui_, reach[h], {cx + 48, py + 22 + 18.f * float(h), cw - 64, 18}, type::bodySmall,
                          P.colorOnSurfaceVariant);
                py += 18.f * float(reach.size() - 1);
            } else {
                label(ui_, permLine(bit, m), {cx + 48, py + 22, cw - 64, 18}, type::bodySmall, P.colorOnSurfaceVariant);
            }
            py += 48;
        }
        if (plugins::hasImePart(m)) {
            glyph(ui_, "keyboard", cx + 28, py + 20, 20, P.primary);
            label(ui_, "Handle keystrokes and read surrounding text", {cx + 48, py + 2, cw - 64, 20}, type::bodyMedium, P.colorOnSurface);
            label(ui_, "Active while this input method is selected", {cx + 48, py + 22, cw - 64, 18}, type::bodySmall, P.colorOnSurfaceVariant);
            py += 48;
        }
        if (bool sentence = false; plugins::hasCorrector(m, &sentence)) {
            glyph(ui_, "spellcheck", cx + 28, py + 20, 20, P.primary);
            label(ui_, sentence ? "Correct words by the sentence they are in" : "Correct the words you type", {cx + 48, py + 2, cw - 64, 20}, type::bodyMedium,
                  P.colorOnSurface);
            label(ui_, "Active while its language is selected", {cx + 48, py + 22, cw - 64, 18}, type::bodySmall, P.colorOnSurfaceVariant);
            py += 48;
        }
        if (plugins::hasSpatial(m)) {
            glyph(ui_, "volume_up", cx + 28, py + 20, 20, P.primary);
            label(ui_, "Hear what your apps play, and change how it sounds", {cx + 48, py + 2, cw - 64, 20}, type::bodyMedium, P.colorOnSurface);
            label(ui_, "Active while it is the engine chosen under Sound", {cx + 48, py + 22, cw - 64, 18}, type::bodySmall, P.colorOnSurfaceVariant);
            py += 48;
        }
        for (const auto &a : m.fileActions) {  // its helpers: entries in Files' menu
            glyph(ui_, "check_circle", cx + 28, py + 20, 20, P.primary);
            label(ui_, "Add “" + a.title + "” to Files' menu", {cx + 48, py + 2, cw - 64, 20}, type::bodyMedium, P.colorOnSurface);
            label(ui_, "Opens the files you choose there in it: read, with new files saved beside them", {cx + 48, py + 22, cw - 64, 18},
                  type::bodySmall, P.colorOnSurfaceVariant);
            py += 48;
        }
        const PillSpec ok{.text = "Allow and turn on", .variant = PillVariant::Filled};
        const PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text};
        const float okW = pillWidth(ui_, ok), cancelW = pillWidth(ui_, cancel);
        pillButton(ui_, "pkg/consent/ok/" + m.id, cx + cw - 16 - okW, py + 4, ok);
        pillButton(ui_, "pkg/consent/cancel", cx + cw - 24 - okW - cancelW, py + 4, cancel);
        y += consentH(p);
    }
    y += 16.f;
}

// ---- one plugin's details --------------------------------------------------------------------

void App::pkgDetailPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto *pp = pkgFind(pkgDetail_);
    if (!pp) return;
    const auto &p = *pp;
    const auto &m = p.manifest;
    const bool on = p.error.empty() && pkgEnabled_.enabled(m.id);
    const auto status = pkgStatus_.find(m.id);
    const auto divider = [&] { fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f)); };

    pillButton(ui_, "pkg/back", x, y, {.text = "Plugins", .icon = "arrow_back", .variant = PillVariant::Text});
    y += 44;

    // Header: icon, name, version, author, what it is, its state, the switch.
    // Its square, larger than in the list.
    constexpr float kSquare = 96;
    plugins::preview::tile(ui_, {x + 4, y, kSquare, kSquare}, m, p.dir);
    const float tx = x + kSquare + 20, tw = w - kSquare - 20 - kSwitchW - 12;
    label(ui_, m.name.empty() ? m.id : m.name, {tx, y, tw, 30}, type::titleLarge, P.colorOnSurface);
    label(ui_, "v" + m.version + (m.author.empty() ? "" : " · " + m.author) + " · " + (p.system ? "System plugin" : p.preinstalled ? (p.image.empty() ? std::string("Preinstalled") : "Preinstalled, updated from v" + p.shippedVersion) : !p.image.empty() ? fs::path(p.image).filename().string() : "Your plugin") + " · " + pkgStateText(p),
          {tx, y + 32, tw, 20}, type::bodySmall, P.colorOnSurfaceVariant);
    if (p.error.empty() && !pkgEnabled_.classChanged(p))
        toggleSwitch(ui_, "pkg/sw/" + m.id, x + w - kSwitchW - 4, y + 14, on || pkgConsent_ == m.id, !readOnly_, true);
    float under = y + kSquare + 8;
    if (!m.description.empty()) {
        const auto ls = wrap(ui_, m.description, type::bodyMedium, w - kSquare - 24, 4);
        under = std::max(under, lines(ui_, ls, tx, y + 72, 20, type::bodyMedium, P.colorOnSurface) + 8);
    }
    y = under;
    if (p.error.empty() && !p.system) {
        label(ui_, p.publisher.empty() && p.preinstalled ? std::string("Not signed: only a system update changes it") : p.publisher.empty() ? std::string("Not signed") : "Signed by its author (" + plugins::signature::fingerprint(p.publisher) + ")", {x + 4, y, w - 8, 20},
              type::bodySmall, P.colorOnSurfaceVariant);
        y += 24;
        if (plugins::confined(p)) {  // docs/plugins.md "Connected and confined packages"
            label(ui_, privateLine(m),
                  {x + 4, y, w - 8, 20}, type::bodySmall, P.colorOnSurfaceVariant);
            y += 24;
        }
        bool shares = false;
        for (const auto &bw : m.barWidgets) shares |= bw.shareWithBars;
        if (shares) {  // docs/plugins.md "Bar widgets in a confined bar"
            label(ui_, "Shares its bar widget's readings with private bars (they can't pass them on)", {x + 4, y, w - 8, 20},
                  type::bodySmall, P.colorOnSurfaceVariant);
            y += 24;
        }
        if (!m.publishes.empty()) {  // docs/plugins.md "Feeds"
            std::string kinds;
            for (const auto &k : m.publishes) kinds += (kinds.empty() ? "" : ", ") + k;
            label(ui_, "Publishes for private plugins: " + kinds + " (they can't pass it on)", {x + 4, y, w - 8, 20}, type::bodySmall,
                  P.colorOnSurfaceVariant);
            y += 24;
        }
    }
    y += 16;
    if (pkgEnabled_.classChanged(p)) {
        const std::string was = pkgEnabled_.pluginClass(m.id);
        const std::string now = plugins::packageClass(m, p.system);
        section("pkg/class", "Class changed (" + was + " → " + now + ")", x, y, w);
        const auto warn = wrap(ui_,
                               "This plugin changed class (" + was + " → " + now +
                                   "). Continuing wipes its existing storage and allows the new version access. "
                                   "Removing it preserves the existing storage.",
                               type::bodyMedium, w - 24, 4);
        const float ch = float(warn.size()) * 20.f + (m.appPart.empty() ? 76.f : 100.f);
        card({x, y, w, ch});
        float cy = lines(ui_, warn, x + 12, y + 24, 20, type::bodyMedium, P.errorColor) + 8;
        if (!m.appPart.empty()) {
            label(ui_, "Encrypted app storage: sudo stillwater-storage reset-class " + m.id,
                  {x + 12, cy, w - 24, 18}, type::bodySmall, P.colorOnSurfaceVariant);
            cy += 24;
        }
        const PillSpec wipe{.text = "Wipe storage & continue", .icon = "delete_forever",
                            .variant = PillVariant::Filled, .destructive = true, .compact = false, .enabled = !readOnly_};
        const PillSpec keep{.text = "Remove & keep storage", .icon = "folder_off",
                            .variant = PillVariant::Outlined, .compact = false, .enabled = !readOnly_};
        const float ww = pillWidth(ui_, wipe);
        pillButton(ui_, "pkg/class/wipe/" + m.id, x + 12, cy + 4, wipe);
        pillButton(ui_, "pkg/class/remove/" + m.id, x + 20 + ww, cy + 4, keep);
        y += ch + 16;
    }
    if (!p.error.empty()) {
        section("pkg/problem", "Can't be used", x, y, w);
        card({x, y, w, 64});
        row("pkg/error", p.error, p.image.empty() ? p.dir : p.image, "error", x, y, w);
        y += 24;
        return;
    }

    pkgDownloads(m, x, y, w);

    // Permissions: what it asked for; each can be taken back (the plugin restarts without it).
    if (const auto bits = permBits(m.permissions); !bits.empty()) {
        section("pkg/perms", "Permissions", x, y, w);
        const uint32_t granted = pkgEnabled_.granted(m.id);
        const auto netNote = [&](uint32_t bit) {
            return bit == plugins::PermNet && !m.net.empty() ? std::string("Only the websites listed below")
                 : bit == plugins::PermSockets && !m.endpoints.empty() ? std::string("Only the servers listed below") : permLine(bit, m);
        };
        card({x, y, w, 64.f * float(bits.size())});
        for (size_t i = 0; i < bits.size(); ++i) {
            if (i > 0) divider();
            const Box slot = listRow(ui_, "pkg/permrow/" + m.id + "/" + std::to_string(bits[i]), {x + 4, y + 4, w - 8, 56}, {
                .icon = "verified_user",
                .text = plugins::permTitle(bits[i]),
                .supportingText = on ? netNote(bits[i]) : permLine(bits[i], m) + " · asked when you turn it on",
                .trailingWidth = kSwitchW,
                .flags = kNoHover,
            });
            toggleSwitch(ui_, "pkg/perm/" + m.id + "/" + std::to_string(bits[i]), slot.x, slot.cy() - kSwitchH / 2.f,
                         on && (granted & bits[i]), on && !readOnly_, true);
            y += 64;
        }
        y += 16;
    }

    // Websites (net): each host it lists; approved when it was turned on, or waiting (an update added
    // it: allowed the next time it is turned on).
    if (!m.net.empty() && (m.permissions & plugins::PermNet)) {
        section("pkg/net", "Websites", x, y, w);
        const bool netOn = on && (pkgEnabled_.granted(m.id) & plugins::PermNet);
        const auto ok = pkgEnabled_.hosts(m);
        card({x, y, w, 64.f * float(m.net.size())});
        for (size_t i = 0; i < m.net.size(); ++i) {
            const auto &r = m.net[i];
            if (i > 0) divider();
            const bool in = std::any_of(ok.begin(), ok.end(), [&](const plugins::NetRule &o) { return o.text == r.text; });
            const bool here = r.host == "localhost" || r.host.ends_with(".localhost") || plugins::addressKind(r.host) == plugins::AddressKind::Machine;
            std::string sub = r.lan ? "May be on your local network" : here ? "On this computer" : r.local ? "On your local network" : "On the internet";
            if (!r.https) sub += " · unencrypted (http)";
            if (!netOn) sub += " · asked when you turn it on";
            else if (!in) sub += " · not allowed yet: turn the plugin off and on";
            listRow(ui_, "pkg/netrow/" + m.id + "/" + std::to_string(i), {x + 4, y + 4, w - 8, 56}, {
                .icon = netOn && in ? "public" : "public_off",
                .text = r.lan ? r.text.substr(4) : r.text,
                .supportingText = sub,
                .flags = kNoHover,
            });
            y += 64;
        }
        y += 16;
    }

    // Servers (sockets): the known ones, and those whose address the person gave (Forget takes it back; the app asks again).
    if (!m.endpoints.empty() && (m.permissions & plugins::PermSockets)) {
        section("pkg/servers", "Servers", x, y, w);
        const bool netOn = on && (pkgEnabled_.granted(m.id) & plugins::PermSockets);
        card({x, y, w, 64.f * float(m.endpoints.size())});
        for (size_t i = 0; i < m.endpoints.size(); ++i) {
            const auto &e = m.endpoints[i];
            if (i > 0) divider();
            const bool asks = e.address.empty();
            const std::string at = pkgEnabled_.endpoint(m, e.id);
            std::string sub = at.empty() ? (!netOn ? "Asked when you turn it on" : asks ? "Not chosen: it asks when it needs it" : "Not allowed yet: turn the plugin off and on")
                                         : (at.rfind("lan:", 0) == 0 ? at.substr(4) : at);
            sub += e.tls ? " · encrypted" : " · encrypted only if the app does it";
            const PillSpec pill{.text = "Forget", .variant = PillVariant::Tonal, .compact = true};
            const float pw = asks && !at.empty() && !readOnly_ ? pillWidth(ui_, pill) : 0.f;
            const Box slot = listRow(ui_, "pkg/serverrow/" + m.id + "/" + e.id, {x + 4, y + 4, w - 8, 56}, {
                .icon = at.empty() ? "public_off" : "lan",
                .text = e.title,
                .supportingText = sub,
                .trailingWidth = pw,
                .flags = kNoHover,
            });
            if (pw > 0) pillButton(ui_, "pkg/unserver/" + m.id + "/" + e.id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
            y += 64;
        }
        y += 16;
    }

    // What it really reached: Connections > Stillwater network.
    if (on && ((!m.net.empty() && (m.permissions & plugins::PermNet)) || (!m.endpoints.empty() && (m.permissions & plugins::PermSockets)))) {
        const PillSpec pill{.text = "See its connections", .icon = "hub", .variant = PillVariant::Text, .compact = true};
        pillButton(ui_, "pkg/connections/" + m.id, x, y - 8, pill);
        y += pillHeight(pill) + 4;
    }

    // Folders: what it may ask for, and what was picked for each (Remove takes it back; the app asks
    // again when it needs it).
    if (!m.folders.empty() && (m.permissions & plugins::PermFiles)) {
        section("pkg/folders", "Folders", x, y, w);
        card({x, y, w, 64.f * float(m.folders.size())});
        for (size_t i = 0; i < m.folders.size(); ++i) {
            const auto &f = m.folders[i];
            if (i > 0) divider();
            const plugins::FolderGrant *g = on ? pkgEnabled_.folder(m.id, f.id) : nullptr;
            std::string where = g ? g->path : "Not chosen: it asks when it needs it";
            const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
            if (g && !home.empty() && where.rfind(home, 0) == 0) where = "~" + where.substr(home.size());
            const PillSpec pill{.text = "Remove", .variant = PillVariant::Tonal, .compact = true};
            const float pw = g && !readOnly_ ? pillWidth(ui_, pill) : 0.f;
            const Box slot = listRow(ui_, "pkg/folderrow/" + m.id + "/" + f.id, {x + 4, y + 4, w - 8, 56}, {
                .icon = g ? "folder_open" : "folder",
                .text = f.title + (f.write ? " · read and write" : " · read only"),
                .supportingText = where,
                .trailingWidth = pw,
                .flags = kNoHover,
            });
            if (pw > 0) pillButton(ui_, "pkg/unfolder/" + m.id + "/" + f.id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
            y += 64;
        }
        y += 16;
    }

    // What it adds: each contribution, with a way to use it where there is one.
    struct Add { std::string id, icon, title, sub, trailing, pill, pillId, pinId; };
    std::vector<Add> adds;
    if (!m.filesPart.empty()) adds.push_back({"files", "folder", "Places in Files", "Runs inside Files", "", "", ""});
    if (!m.archivePart.empty()) adds.push_back({"archive", "folder_zip", "Archive browser in Files", "Runs lazily on a worker thread", "", "", ""});
    for (const auto &d : m.settingsPages) {
        const auto pid = pageIdFor(m.id, d.id);
        const bool drawn = d.from != "schema";
        adds.push_back({"page/" + d.id, glyphOf(d.icon, "settings"), d.title, drawn ? "Settings page (drawn by the plugin)" : "Settings page", "",
                        on ? "Open" : "", "pkg/open/" + pid});
    }
    for (const auto &d : m.barStyles) {
        const auto sid = barStyleIdFor(m.id, d.id);
        const bool inUse = barStyle_ == sid;
        adds.push_back({"style/" + d.id, "toolbar", d.title, d.description.empty() ? "Bar style" : "Bar style · " + d.description,
                        inUse ? "In use" : "", on && !inUse ? "Use" : "", "pkg/style/" + sid});
    }
    for (const auto &d : m.styles) {
        const auto sid = stillwater::ui::style::packageId(m.id, d.id);
        const bool inUse = stillwater::qs::textValue(stillwater::qs::shellConfPath(), "Style", "name") == sid;
        adds.push_back({"look/" + d.id, "palette", d.title, d.description.empty() ? "Style" : "Style · " + d.description, inUse ? "In use" : "", on && !inUse ? "Use" : "",
                        "pkg/look/" + sid});
    }
    for (const auto &d : m.barWidgets) {
        if (d.slot == "shortcut")  // a shortcut: in the control centre, and on the bar when pinned
            adds.push_back({"bar/" + d.id, barGlyphOf(p, d.icon), d.title,
                            on ? "Shortcut in the control centre · on the bar when pinned" : "Shortcut", "", "", "", "ext:" + m.id + "/" + d.id});
        else
            adds.push_back({"bar/" + d.id, barGlyphOf(p, d.icon), d.title, "Bar button", "", "", ""});
    }
    for (const auto &d : m.desktopWidgets)
        adds.push_back({"desk/" + d.id, glyphOf(d.icon, "dashboard"), d.title,
                        "Desktop widget · " + std::to_string(d.cellsW) + "×" + std::to_string(d.cellsH) + " cells", "", "", ""});
    for (const auto &d : m.commands) {
        std::string keys = d.keys.empty() ? "" : d.keys + " (suggested)";
        if (status != pkgStatus_.end())
            for (const auto &[cmd, k] : status->second.keys)
                if (cmd == d.id) keys = k;
        adds.push_back({"cmd/" + d.id, "terminal", d.title, keys.empty() ? "Command (in the palette)" : "Command · " + keys, "", "", ""});
    }
    for (size_t i = 0; i < m.windowRules.size(); ++i) {
        const auto &r = m.windowRules[i];
        std::string match = r.appId ? "app " + *r.appId : r.title ? "title " + *r.title : "every window";
        std::string what;
        if (r.floating) what += *r.floating ? "float" : "tile";
        if (r.maximized && *r.maximized) what += what.empty() ? "maximize" : ", maximize";
        if (r.size) what += (what.empty() ? "" : ", ") + std::to_string(int(r.size->first)) + "×" + std::to_string(int(r.size->second));
        if (r.workspace) what += (what.empty() ? "" : ", ") + std::string("workspace ") + std::to_string(*r.workspace + 1);
        if (r.output) what += (what.empty() ? "" : ", ") + std::string("on ") + *r.output;
        adds.push_back({"rule/" + std::to_string(i), "rule", "Window rule: " + match, what.empty() ? "Window rule" : what, "", "", ""});
    }
    for (const auto &ld : m.languages) {
        if (ld.ui && ld.ui->any()) {
            adds.push_back({"lang-ui/" + ld.locale, "translate", ld.nativeName + " (" + ld.locale + ")",
                            "UI translation pack" + (ld.direction == "rtl" ? std::string(" · RTL") : std::string()), "", "", ""});
        }
        for (const auto &in : ld.inputs) {
            std::string sub = "Input source";
            if (!in.xkb.layout.empty()) sub += " · XKB " + in.xkb.layout + (in.xkb.variant.empty() ? "" : "/" + in.xkb.variant);
            if (in.imeKind != "none") sub += " · IME (" + in.imeKind + ")";
            if (in.autocorrect.any()) sub += " · autocorrect";
            adds.push_back({"lang-in/" + in.id, "keyboard", in.title.empty() ? ld.nativeName : in.title, sub, "",
                            on ? "Configure" : "", "pkg/open/ime"});
        }
    }
    for (const auto &b : m.barStyles)
        if (!b.hints.appIcons.empty()) adds.push_back({"icons/" + b.id, "apps", "App icons", "While its bar is in use; an app it has none for keeps its own", "", "", ""});
    if (!adds.empty()) {
        section("pkg/adds", "What it adds", x, y, w);
        card({x, y, w, 64.f * float(adds.size())});
        for (size_t i = 0; i < adds.size(); ++i) {
            const auto &a = adds[i];
            if (i > 0) divider();
            const PillSpec pill{.text = a.pill, .variant = PillVariant::Tonal, .compact = true};
            const float pw = !a.pinId.empty() ? kSwitchW : a.pill.empty() ? 0.f : pillWidth(ui_, pill);
            const Box slot = listRow(ui_, "pkg/add/" + a.id, {x + 4, y + 4, w - 8, 56}, {
                .icon = a.icon,
                .text = a.title,
                .supportingText = a.sub,
                .trailingText = a.trailing,
                .trailingWidth = pw,
                .flags = kNoHover,
            });
            if (!a.pinId.empty())
                toggleSwitch(ui_, "pkg/pin/" + a.pinId, slot.right() - pw, slot.cy() - kSwitchH / 2.f,
                             on && stillwater::svc::launcher::barActionPinned(a.pinId), on && !readOnly_, true);
            else if (pw > 0) pillButton(ui_, a.pillId, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
            y += 64;
        }
        y += 16;
    }

    // Storage: what it keeps, and a way to clear it (two clicks).
    section("pkg/storage", "Storage", x, y, w);
    {
        card({x, y, w, 64});
        const bool asking = pkgConfirm_ == "clear/" + m.id;
        const PillSpec pill{.text = asking ? "Clear: are you sure?" : "Clear data", .variant = asking ? PillVariant::Filled : PillVariant::Tonal,
                            .destructive = asking, .compact = true};
        const float pw = pillWidth(ui_, pill);
        const Box slot = listRow(ui_, "pkg/data/" + m.id, {x + 4, y + 4, w - 8, 56}, {
            .icon = "storage",
            .text = sizeText(plugins::dataSize(m.id)),
            .supportingText = "What the plugin keeps between sessions",
            .trailingWidth = pw,
            .flags = kNoHover,
        });
        pillButton(ui_, "pkg/clear/" + m.id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
        y += 64 + 16;
    }

    // Activity: the interface layer's account of it (plugin-status.json).
    if (on && status != pkgStatus_.end()) {
        const auto &s = status->second;
        section("pkg/activity", "Activity", x, y, w);
        const size_t shown = std::min<size_t>(s.log.size(), 8);
        const float h = 64 + (s.error.empty() ? 0.f : 24.f) + (shown ? 12.f + 20.f * float(shown) : 0.f);
        card({x, y, w, h});
        const float top = y;
        listRow(ui_, "pkg/state/" + m.id, {x + 4, y + 4, w - 8, 56}, {
            .icon = s.state == "running" ? "play_circle" : s.state == "asleep" ? "bedtime" : s.state == "loading" ? "hourglass_top" : "stop_circle",
            .text = pkgStateText(p),
            .supportingText = s.loadMs ? "Started in " + std::to_string(s.loadMs) + " ms" : "",
            .flags = kNoHover,
        });
        y += 64;
        if (!s.error.empty()) {
            label(ui_, s.error, {x + 20, y, w - 40, 20}, type::bodySmall, P.errorColor);
            y += 24;
        }
        if (shown) {
            y += 4;
            for (size_t i = s.log.size() - shown; i < s.log.size(); ++i) {
                label(ui_, s.log[i], {x + 20, y, w - 40, 20}, type::bodySmall, P.colorOnSurfaceVariant);
                y += 20;
            }
        }
        y = top + h + 16;
    }

    // Problems: manifest entries that were skipped.
    if (!m.warnings.empty()) {
        section("pkg/warnings", "Problems", x, y, w);
        card({x, y, w, 48.f * float(m.warnings.size())});
        for (size_t i = 0; i < m.warnings.size(); ++i) {
            if (i > 0) divider();
            listRow(ui_, "pkg/warn/" + std::to_string(i), {x + 4, y + 4, w - 8, 40}, {.icon = "warning", .text = m.warnings[i], .flags = kNoHover});
            y += 48;
        }
        y += 16;
    }

    pkgCredits(m, x, y, w);

    // A preinstalled one: never removed; its updates can be (back to the shipped version).
    if (p.preinstalled && !p.image.empty()) {
        const bool asking = pkgConfirm_ == "unupdate/" + m.id;
        const PillSpec pill{.text = asking ? "Back to v" + p.shippedVersion + "?" : std::string("Uninstall updates"), .icon = "history",
                            .variant = asking ? PillVariant::Filled : PillVariant::Outlined, .compact = false};
        pillButton(ui_, "pkg/unupdate/" + m.id, x + 4, y, pill);
        y += 56;
    }
    // Remove: only the person's own packages (system and preinstalled ones come with the system).
    if (!p.system && !p.preinstalled) {
        const bool asking = pkgConfirm_ == "remove/" + m.id;
        const PillSpec pill{.text = asking ? "Remove it and its data?" : "Remove plugin", .icon = "delete",
                            .variant = asking ? PillVariant::Filled : PillVariant::Outlined, .destructive = true, .compact = false};
        pillButton(ui_, "pkg/remove/" + m.id, x + 4, y, pill);
        y += 56;
    }
}

// ---- a plugin's own page (plugin_ui.hpp) -----------------------------------------------------

namespace {
void openInBrowser(const std::string &url) {
    if (::fork() != 0) return;
    if (::fork() == 0) {
        ::execlp("xdg-open", "xdg-open", url.c_str(), static_cast<char *>(nullptr));
        ::_exit(127);
    }
    ::_exit(0);
}
}  // namespace

// ---- what a package lists to download (plugins/downloads.hpp) ----------------------------------

namespace {
std::string filled(std::string text, std::initializer_list<std::pair<const char *, std::string>> with) {
    for (const auto &[name, value] : with)
        if (const size_t at = text.find(name); at != std::string::npos) text.replace(at, std::strlen(name), value);
    return text;
}
}  // namespace

void App::pkgDownloads(const plugins::Manifest &m, float x, float &y, float w) {
    if (m.downloads.empty()) return;
    using stillwater::i18n::tr;
    using plugins::DownloadState;
    const auto &P = ui_.pal();
    section("pkg/downloads", tr("settings.downloads.title", "Downloads"), x, y, w);
    label(ui_, tr("settings.downloads.about", "Settings downloads these when you ask it to. The plugin itself stays offline."), {x + 4, y, w - 8, 20}, type::bodySmall,
          P.colorOnSurfaceVariant);
    y += 28;
    for (const auto &d : m.downloads) {
        const std::string id = m.id + "/" + d.id;
        const DownloadState state = plugins::downloadState(m.id, d);
        const bool running = fetch_ && fetch_->package() == m.id && fetch_->decl().id == d.id;
        const auto failed = fetchFailed_.find(id);
        const uint64_t all = plugins::downloadBytes(d);
        const std::string size = sizeText(all), host = plugins::downloadHost(d);
        const auto about = wrap(ui_, d.description, type::bodySmall, w - 64, 4);
        const auto why = failed == fetchFailed_.end() || running ? std::vector<std::string>() : wrap(ui_, failed->second, type::bodySmall, w - 64, 3);
        const bool links = !d.source.empty() || !d.license.empty();
        card({x, y, w, 64.f + 18.f * float(about.size() + why.size()) + (links ? 48.f : 12.f)});

        std::string sub, pillText, what;
        PillVariant look = PillVariant::Tonal;
        if (running) {
            sub = filled(tr("settings.downloads.progress", "{got} of {size}"), {{"{got}", sizeText(fetch_->got())}, {"{size}", size}});
            pillText = tr("settings.downloads.cancel", "Cancel"), what = "cancel";
        } else if (state == DownloadState::Installed) {
            sub = filled(tr("settings.downloads.here", "Downloaded · {size}"), {{"{size}", size}});
            pillText = tr("settings.downloads.remove", "Remove"), what = "remove";
        } else {
            const bool old = state == DownloadState::Outdated;
            sub = filled(old ? tr("settings.downloads.outdated", "An update is available · {size} from {host}") : tr("settings.downloads.offer", "{size} from {host}"),
                         {{"{size}", size}, {"{host}", host}});
            pillText = !why.empty() ? tr("settings.downloads.retry", "Try again") : old ? tr("settings.downloads.update", "Update") : tr("settings.downloads.get", "Download");
            what = "get", look = PillVariant::Filled;
        }
        const PillSpec pill{.text = pillText, .variant = look, .compact = true, .enabled = !readOnly_ && (running ? !fetch_->cancelled() : !fetch_ || what == "remove")};
        const float pw = pillWidth(ui_, pill);
        const Box slot = listRow(ui_, "pkg/dlrow/" + id, {x + 4, y + 4, w - 8, 56}, {
            .icon = state == DownloadState::Installed ? "download_done" : "download",
            .text = d.title,
            .supportingText = sub,
            .trailingWidth = pw,
            .flags = kNoHover,
        });
        pillButton(ui_, "pkg/dl/" + what + "/" + id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
        if (running) {
            const Box line{x + 48, y + 56, w - 64, 3};
            fill(ui_, line, 1.5f, P.surfaceContainerHighest);
            fill(ui_, {line.x, line.y, line.w * float(std::min(1.0, double(fetch_->got()) / double(std::max<uint64_t>(all, 1)))), line.h}, 1.5f, P.primary);
        }
        lines(ui_, about, x + 48, y + 64 + 12, 18, type::bodySmall, P.colorOnSurfaceVariant);
        lines(ui_, why, x + 48, y + 64 + 12 + 18.f * float(about.size()), 18, type::bodySmall, P.errorColor);
        if (links) {
            float lx = x + 36;
            const float ly = y + 64.f + 18.f * float(about.size() + why.size()) + 6;
            if (!d.source.empty()) {
                const PillSpec s{.text = tr("settings.downloads.source", "Project page"), .icon = "open_in_new", .variant = PillVariant::Text, .compact = true};
                pillButton(ui_, "pkg/dl/source/" + id, lx, ly, s);
                lx += pillWidth(ui_, s) + 4;
            }
            if (!d.license.empty()) {
                const PillSpec s{.text = filled(tr("settings.downloads.license", "Licence: {name}"), {{"{name}", d.license}}), .icon = "gavel", .variant = PillVariant::Text, .compact = true,
                                 .enabled = !d.licenseUrl.empty()};
                pillButton(ui_, "pkg/dl/license/" + id, lx, ly, s);
            }
        }
        y += 64.f + 18.f * float(about.size() + why.size()) + (links ? 48.f : 12.f) + 8;
    }
    y += 8;
}

// Its licence, and whose work is in it.
void App::pkgCredits(const plugins::Manifest &m, float x, float &y, float w) {
    using stillwater::i18n::tr;
    std::vector<plugins::CreditDecl> all;
    if (!m.license.empty()) all.push_back({tr("settings.credits.itself", "The plugin itself"), m.author, m.license, m.licenseUrl, {}});
    all.insert(all.end(), m.credits.begin(), m.credits.end());
    if (all.empty()) return;
    section("pkg/credits", tr("settings.credits.title", "Licences"), x, y, w);
    card({x, y, w, 64.f * float(all.size())});
    for (size_t i = 0; i < all.size(); ++i, y += 64) {
        const auto &c = all[i];
        const std::string at = "/" + m.id + "/" + std::to_string(i);
        if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(ui_.pal().outlineVariant, 0.35f));
        const PillSpec source{.text = tr("settings.downloads.source", "Project page"), .icon = "open_in_new", .variant = PillVariant::Text, .compact = true};
        const PillSpec text{.text = tr("settings.credits.read", "Read licence"), .icon = "gavel", .variant = PillVariant::Text, .compact = true};
        const float sw = c.source.empty() ? 0.f : pillWidth(ui_, source) + 4, tw = c.licenseUrl.empty() ? 0.f : pillWidth(ui_, text);
        const Box slot = listRow(ui_, "pkg/creditrow" + at, {x + 4, y + 4, w - 8, 56}, {
            .icon = "license",
            .text = c.what,
            .supportingText = c.license + (c.author.empty() ? "" : " \u00b7 " + c.author),
            .trailingWidth = sw + tw,
            .flags = kNoHover,
        });
        if (sw > 0) pillButton(ui_, "pkg/credit/source" + at, slot.right() - sw - tw, slot.cy() - pillHeight(source) / 2, source);
        if (tw > 0) pillButton(ui_, "pkg/credit/license" + at, slot.right() - tw, slot.cy() - pillHeight(text) / 2, text);
    }
    y += 16;
}

bool App::pkgCreditEvent(const std::string &tail) {  // {source | license}/<id>/<which, as pkgCredits counts them>
    const size_t a = tail.find('/'), b = tail.rfind('/');
    const auto *p = a == std::string::npos || b == a ? nullptr : pkgFind(tail.substr(a + 1, b - a - 1));
    if (!p || !p->error.empty()) return true;
    const auto &m = p->manifest;
    size_t i = size_t(std::atoi(tail.c_str() + b + 1));
    const bool source = tail.compare(0, a, "source") == 0;
    std::string url;
    if (!m.license.empty() && i-- == 0) url = source ? std::string() : m.licenseUrl;
    else if (i < m.credits.size()) url = source ? m.credits[i].source : m.credits[i].licenseUrl;
    if (!url.empty()) openInBrowser(url);
    return true;
}

bool App::pkgDownloadEvent(const std::string &what, const std::string &tail) {
    const auto slash = tail.find('/');
    const auto *p = slash == std::string::npos ? nullptr : pkgFind(tail.substr(0, slash));
    if (!p || !p->error.empty()) return true;
    const auto &all = p->manifest.downloads;
    const auto d = std::find_if(all.begin(), all.end(), [&](const plugins::DownloadDecl &o) { return o.id == tail.substr(slash + 1); });
    if (d == all.end()) return true;
    if (what == "source" || what == "license") {
        const std::string &url = what == "source" ? d->source : d->licenseUrl;
        if (!url.empty()) openInBrowser(url);
        return true;
    }
    if (readOnly_) return true;
    if (what == "cancel" && fetch_ && fetch_->package() == p->manifest.id && fetch_->decl().id == d->id) fetch_->cancel();
    if (what == "remove" && !plugins::downloadRemove(p->manifest.id, d->id)) notify({Notice::Error, "Could not remove " + plugins::downloadDir(p->manifest.id, d->id)});
    if (what == "get" && !fetch_) {
        fetchFailed_.erase(tail);
        fetch_ = std::make_unique<plugins::Fetch>(p->manifest.id, *d, [fd = pickerFd_] {
            const uint64_t one = 1;
            if (fd >= 0) (void)!::write(fd, &one, sizeof one);
        });
    }
    dirty_ = true;
    return true;
}

void App::pkgFetched() {
    if (!fetch_) return;
    dirty_ = true;
    if (!fetch_->ended()) return;
    const std::string id = fetch_->package() + "/" + fetch_->decl().id;
    if (fetch_->error().empty())
        notify({Notice::Success, filled(stillwater::i18n::tr("settings.downloads.done", "{name} is ready"), {{"{name}", fetch_->decl().title}})});
    else if (!fetch_->cancelled())
        fetchFailed_[id] = fetch_->error();
    fetch_.reset();
}

bool App::plugUi(const plugins::Package &p, const std::string &pageId, float x, float &y, float w) {
    const auto &m = p.manifest;
    const std::string key = m.id + "/" + pageId + "/" + m.version + "/" + p.dir + "/" + std::to_string(stampOf(p.dir + "/" + m.settingsPart));
    if (key != plugUiKey_ || !plugUi_) {
        plugUi_.reset();
        plugUiKey_ = key;
        PluginUi::Hooks h;
        h.wake = [this] { dirty_ = plugUiFrame_ = true; };
        h.readOnly = readOnly_;
        h.copy = [](const std::string &text) { copyText(text); };
        h.openUrl = [](const std::string &url) { openInBrowser(url); return true; };
        h.bar = [this, pkg = m.id](PluginUi::BarNow &b) {
            for (const auto &s : barStylesInstalled_) {
                if (s.id != barStyle_ || s.package != pkg) continue;
                std::string dashed = "ext-" + pkg + "-";
                std::replace(dashed.begin(), dashed.end(), '.', '-');
                b = {s.id.substr(std::min(dashed.size(), s.id.size())), std::clamp(barStyleHeight_ > 0 ? barStyleHeight_ : s.thickness, s.min, s.max),
                     s.min, s.max, s.floats, barStyleFloat_, s.flights, barStyleShrink_};
                return true;
            }
            return false;
        };
        h.barSet = [this](uint32_t op, int value) {
            if (op == SWR_BAR_SETTINGS_THICKNESS && value != barStyleHeight_) wmSendLine("SET_BAR_STYLE_HEIGHT " + std::to_string(barStyleHeight_ = value));
            else if (op == SWR_BAR_SETTINGS_FLOATS) wmSendLine((barStyleFloat_ = value != 0) ? "SET_BAR_STYLE_FLOAT 1" : "SET_BAR_STYLE_FLOAT 0");
            else if (op == SWR_BAR_SETTINGS_SHRINKS) wmSendLine((barStyleShrink_ = value != 0) ? "SET_BAR_STYLE_SHRINK 1" : "SET_BAR_STYLE_SHRINK 0");
            dirty_ = true;
        };
        if (pkgEnabled_.classChanged(p)) {  // as the interface layer: not before the person has seen to it
            plugUi_.reset();
            plugUiError_ = "its class changed: see its page under Plugins";
            return false;
        }
        plugUi_ = std::make_unique<PluginUi>(p, pageId, std::move(h));
    }
    const float h = plugUi_->height(ui_, w);
    const Box b{x, y, w, h};
    if (plugUi_->error().empty() && h > 0) card(b);
    plugUi_->paint(ui_, b);
    if (!plugUi_->error().empty()) {
        plugUiError_ = plugUi_->error();
        return false;
    }
    y += h;
    return true;
}

// ---- a plugin's schema page -----------------------------------------------------------------

// Its settings, a row each by their kind, on a card.
void App::pkgSettings(const plugins::Package &p, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &m = p.manifest;
    const std::string &pkgId = m.id;
    const auto divider = [&] { fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f)); };
    // Each row's height, so the card is drawn before its rows.
    const auto rowHeight = [&](const plugins::SettingDecl &d) -> float {
        switch (d.type) {
        case plugins::Value::Boolean: return 56;
        case plugins::Value::Choice: return d.choices.size() <= 4 ? 64 : 48.f + 48.f * float(d.choices.size());
        case plugins::Value::Integer:
        case plugins::Value::Number: return d.min && d.max ? 96 : 64;
        case plugins::Value::Text: return 104;
        }
        return 56;
    };
    float total = 0;
    for (const auto &d : m.settings) total += rowHeight(d);
    card({x, y, w, total});
    for (size_t i = 0; i < m.settings.size(); ++i) {
        const auto &d = m.settings[i];
        const auto v = pkgValue(pkgId, d);
        if (!v) continue;
        if (i > 0) divider();
        const std::string base = "pkgset/" + pkgId + "/" + d.key;
        const float h = rowHeight(d), pad = 20;
        const float top = y;
        switch (d.type) {
        case plugins::Value::Boolean: {
            label(ui_, d.title, {x + pad, y, w - 3 * pad - kSwitchW, h}, type::bodyLarge, P.colorOnSurface);
            toggleSwitch(ui_, base + "/sw", x + w - pad - kSwitchW, y + (h - kSwitchH) / 2.f, v->b, !readOnly_, true);
            break;
        }
        case plugins::Value::Choice: {
            if (d.choices.size() <= 4) {
                std::vector<Segment> segs;
                for (const auto &[val, lab] : d.choices) segs.push_back({val, lab, "", ""});
                const float sw = segmentedWidth(ui_, segs);
                label(ui_, d.title, {x + pad, y, w - sw - 3 * pad, h}, type::bodyLarge, P.colorOnSurface);
                segmented(ui_, base + "/seg", x + w - pad - sw, y + (h - 36) / 2, segs, v->s);
            } else {
                label(ui_, d.title, {x + pad, y + 12, w - 2 * pad, 24}, type::bodyLarge, P.colorOnSurface);
                float ry = y + 44;
                for (const auto &[val, lab] : d.choices) {
                    const bool picked = v->s == val;
                    listRow(ui_, base + "/radio/" + val, {x + 8, ry, w - 16, 44}, {
                        .icon = picked ? "radio_button_checked" : "radio_button_unchecked",
                        .text = lab,
                        .selected = picked,
                        .enabled = !readOnly_,
                    });
                    ry += 48;
                }
            }
            break;
        }
        case plugins::Value::Integer:
        case plugins::Value::Number: {
            const bool integer = d.type == plugins::Value::Integer;
            const double now = integer ? double(v->i) : v->n;
            const std::string text = numberText(now, integer, d.unit);
            if (d.min && d.max) {
                label(ui_, d.title, {x + pad, y + 12, w - 2 * pad - 96, 24}, type::bodyLarge, P.colorOnSurface);
                const float vw = std::max(56.f, textWidth(ui_, text, type::labelLarge) + 24);
                rect(ui_, {x + w - pad - vw, y + 12, vw, 26}, 13, P.secondaryContainer);
                label(ui_, text, {x + w - pad - vw, y + 12, vw, 26}, type::labelLarge, P.colorOnSecondaryContainer, Align::Center);
                const float step = integer ? 1.f : float((*d.max - *d.min) / 100.0);
                seekBar(ui_, base + "/slider", {x + pad, y + 50, w - 2 * pad, 26}, {
                    .range = {float(*d.min), float(*d.max), step, float(now)},
                    .scaleUnit = d.unit,
                    .scaleShown = true,
                    .enabled = !readOnly_,
                });
            } else {
                label(ui_, d.title, {x + pad, y, w / 2, h}, type::bodyLarge, P.colorOnSurface);
                const PillSpec dec{.icon = "remove", .variant = PillVariant::Tonal, .compact = true};
                const PillSpec inc{.icon = "add", .variant = PillVariant::Tonal, .compact = true};
                const float bw = pillWidth(ui_, inc), vw = std::max(64.f, textWidth(ui_, text, type::labelLarge) + 16);
                const float right = x + w - pad, cy = y + h / 2;
                pillButton(ui_, base + "/inc", right - bw, cy - 16, inc);
                label(ui_, text, {right - bw - vw, cy - 16, vw, 32}, type::labelLarge, P.colorOnSurface, Align::Center);
                pillButton(ui_, base + "/dec", right - 2 * bw - vw, cy - 16, dec);
            }
            break;
        }
        case plugins::Value::Text: {
            label(ui_, d.title, {x + pad, y + 12, w - 2 * pad, 24}, type::bodyLarge, P.colorOnSurface);
            const Box field{x + pad, y + 44, w - 2 * pad, 44};
            const std::string editKey = pkgId + "/" + d.key;
            if (focus_ == 11 && pkgEditKey_ == editKey) {
                pkgEditBox_ = field;
                textField(ui_, base + "/text", field, pkgEdit_, {.placeholder = d.def.s, .focused = true});
            } else {
                LineEdit shown;
                shown.text = v->s;
                textField(ui_, base + "/text", field, shown, {.placeholder = d.def.s, .focused = false});
            }
            break;
        }
        }
        y = top + h;
    }
}

void App::pkgSchemaPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto it = pkgPages_.find(page_->id);
    if (it == pkgPages_.end()) return;
    const auto &pkgId = it->second.pkg;
    const auto *pp = pkgFind(pkgId);
    if (!pp) return;
    const auto &m = pp->manifest;
    section(page_->id, it->second.decl.title, x, y, w);
    bool drawn = false;
    if (it->second.decl.from != "schema") {
        drawn = plugUi(*pkgFind(pkgId), it->second.decl.id, x, y, w);
        if (!drawn) {
            card({x, y, w, 64});
            row("pkg/drawn", "Its own page didn't load: its settings are below", plugUiError_, "error", x, y, w);
        }
        y += 24;
    }
    if (m.settings.empty() && !drawn) {
        card({x, y, w, 64});
        row("pkg/nosettings", "Nothing to set", "This plugin has no settings", "tune", x, y, w);
        y += 24;
    }

    if (!drawn && !m.settings.empty()) pkgSettings(*pp, x, y, w);
    y += 16;

    // Where it comes from, and the way back to its details.
    const PillSpec details{.text = "Plugin details", .icon = "extension", .variant = PillVariant::Tonal, .compact = true};
    const PillSpec reset{.text = "Reset to defaults", .icon = "restart_alt", .variant = PillVariant::Text, .compact = true};
    label(ui_, "From " + (m.name.empty() ? m.id : m.name) + " · v" + m.version, {x + 4, y, w / 2, 32}, type::bodySmall, P.colorOnSurfaceVariant);
    const float dw = pillWidth(ui_, details), rw = pillWidth(ui_, reset);
    pillButton(ui_, "pkg/row/" + pkgId, x + w - dw, y, details);
    if (!m.settings.empty()) pillButton(ui_, "pkgreset/" + pkgId, x + w - dw - 8 - rw, y, reset);
    y += 48;
}

// ---- input ----------------------------------------------------------------------------------

// ---- Desktop > Bar shortcuts --------------------------------------------------------------------
// The shortcuts the bar can carry: the shell's own (the more button's tiles) and each enabled
// plugin's (a bar widget with slot "shortcut", "ext:<package>/<widget>"), one switch each for
// [TopBar] quickPins. A disabled plugin's isn't listed (nor shown on the bar); its pin is kept.
// Here, beside the plugin list's helpers; drawn on the Desktop page after the dock.
void App::barShortcuts(float x, float &y, float w) {
    namespace L = stillwater::svc::launcher;
    const auto &P = ui_.pal();
    pkgRefresh(false);
    struct Row { std::string id, icon, title, from; };
    std::vector<Row> rows;
    for (const auto &b : L::builtinShortcuts())
        if (std::string(b.id) != "notifications" || pluginBarInUse())  // the built-in bars always have their bell
            rows.push_back({b.id, b.icon, b.label, "Shell"});
    for (const auto &p : pkgs_) {
        if (!p.error.empty() || !pkgEnabled_.enabled(p.manifest.id)) continue;
        for (const auto &d : p.manifest.barWidgets)
            if (d.slot == "shortcut")
                rows.push_back({"ext:" + p.manifest.id + "/" + d.id, barGlyphOf(p, d.icon), d.title,
                                (p.manifest.name.empty() ? p.manifest.id : p.manifest.name) + " · plugin"});
    }
    auto pinned = [&](const std::string &id) {
        for (const auto &s : barPins_)
            if (L::sameAction(s, id)) return true;
        return false;
    };
    section("shortcuts", "Bar shortcuts", x, y, w);
    const auto intro = wrap(ui_, "Shortcuts pinned to the bar. The bar's ⋯ button lists them all; the pin on one there does the same as its switch here. A long press or a right click on a shortcut opens what more it has, as Screenshot's menu.",
                            type::bodyMedium, w - 8, 3);
    y = lines(ui_, intro, x + 4, y + 10, 20, type::bodyMedium, P.colorOnSurfaceVariant) + 12;
    card({x, y, w, 64.f * float(rows.size())});
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto &r = rows[i];
        if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        const Box slot = listRow(ui_, "desktop/qa/" + r.id, {x + 4, y + 4, w - 8, 56},
                                 {.icon = r.icon, .text = r.title, .supportingText = r.from, .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick});
        toggleSwitch(ui_, "desktop/qa/" + r.id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, pinned(r.id), !readOnly_, false);
        y += 64;
    }
    y += 24;
}

// Desktop > Status icons: when each of the Control menu's items has its icon on a built-in bar
// ([TopBar] statusIcon_<id>). The menu keeps every item's button and tab.
void App::statusIcons(float x, float &y, float w) {
    namespace L = stillwater::svc::launcher;
    const auto &P = ui_.pal();
    const bool plugged = pluginBarInUse();
    section("statusicons", "Status icons", x, y, w);
    const auto intro = wrap(ui_, plugged ? "The bar in use shows its status icons its own way. These are for the built-in bars."
                                         : "When each icon is on the bar. The Control menu keeps the item's button and tab either way.",
                            type::bodyMedium, w - 8, 3);
    y = lines(ui_, intro, x + 4, y + 10, 20, type::bodyMedium, P.colorOnSurfaceVariant) + 12;
    const std::vector<Segment> modes = {{"always", "Always", "", ""}, {"needed", "When needed", "", ""}, {"hidden", "Hidden", "", ""}};
    const float mw = segmentedWidth(ui_, modes, 12.f);
    const auto &items = L::statusItems();
    card({x, y, w, 64.f * float(items.size())});
    for (size_t i = 0; i < items.size(); ++i) {
        const auto &it = items[i];
        if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        const Box slot = listRow(ui_, std::string("desktop/status/") + it.id, {x + 4, y + 4, w - 8, 56},
                                 {.icon = it.icon, .text = it.name, .supportingText = std::string("Needed: ") + it.when, .trailingWidth = mw, .flags = 0});
        segmented(ui_, std::string("desktop/status/") + it.id, slot.x, slot.cy() - 18, modes, L::statusIconMode(it.id), true, 12.f);
        y += 64;
    }
    y += 24;
}

void App::setBarPin(const std::string &id, bool pinned) {
    if (readOnly_ || id.empty()) return;
    stillwater::svc::launcher::setBarAction(id, pinned);
    desktopLoaded_ = false;  // re-read the file (and its stamp) at the next frame
    loadDesktopConfig();
    dirty_ = true;
}

bool App::pkgEvent(const Event &e) {
    std::string tail;
    if (e.under("pkg/credit/", &tail)) return pkgCreditEvent(tail);
    if (e.under("pkg/dl/", &tail)) {
        const auto slash = tail.find('/');
        return slash == std::string::npos || pkgDownloadEvent(tail.substr(0, slash), tail.substr(slash + 1));
    }
    if (e.under("pkg/unfolder/", &tail)) {
        const auto slash = tail.rfind('/');
        if (readOnly_ || slash == std::string::npos) return true;
        pkgEnabled_.load();  // fresh: the app may have just granted another
        pkgEnabled_.removeFolder(tail.substr(0, slash), tail.substr(slash + 1));
        pkgEnabled_.save();
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/unserver/", &tail)) {
        const auto slash = tail.rfind('/');
        const auto *p = slash == std::string::npos ? nullptr : pkgFind(tail.substr(0, slash));
        if (readOnly_ || !p) return true;
        pkgEnabled_.load();
        pkgEnabled_.setEndpoint(p->manifest, tail.substr(slash + 1), "");
        pkgEnabled_.save();
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/pin/", &tail)) {
        if (!readOnly_) setBarPin(tail, !stillwater::svc::launcher::barActionPinned(tail));
        return true;
    }
    if (e.under("pkg/sw/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p || !p->error.empty()) return true;
        if (pkgEnabled_.classChanged(*p)) {
            pkgDetail_ = tail;
            notify({Notice::Info, "Class changed: review the warning and choose an option."});
            dirty_ = true;
            return true;
        }
        if (pkgEnabled_.enabled(tail)) pkgSetEnabled(tail, false, 0);
        else if (pkgConsent_ == tail) pkgConsent_.clear();
        else if (p->manifest.permissions == 0 && !plugins::hasImePart(p->manifest) && !plugins::hasCorrector(p->manifest) && !plugins::hasSpatial(p->manifest)) pkgSetEnabled(tail, true, 0);
        else pkgConsent_ = tail;  // what it asks for, first
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/ask/", &tail)) {
        if (pkgFind(tail)) pkgConsent_ = tail;
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/consent/ok/", &tail)) {
        pkgConsent_.clear();
        if (const auto *p = pkgFind(tail)) pkgSetEnabled(tail, true, p->manifest.permissions);
        return true;
    }
    if (e.is("pkg/consent/cancel")) {
        pkgConsent_.clear();
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/row/", &tail)) {
        if (!pkgFind(tail)) return true;
        pkgDetail_ = tail;
        pkgConfirm_.clear();
        if (!page_ || page_->id != "plugins") navigate("plugins");
        scrollTarget_ = 0;
        ui_.snap("scroll", 0);
        dirty_ = true;
        return true;
    }
    if (e.is("pkg/back")) {
        pkgDetail_.clear();
        pkgConfirm_.clear();
        scrollTarget_ = 0;
        ui_.snap("scroll", 0);
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/perm/", &tail)) {
        const size_t slash = tail.rfind('/');
        if (slash == std::string::npos) return true;
        const std::string id = tail.substr(0, slash);
        const uint32_t bit = uint32_t(std::strtoul(tail.c_str() + slash + 1, nullptr, 10));
        if (!pkgEnabled_.enabled(id)) return true;
        pkgSetEnabled(id, true, pkgEnabled_.granted(id) ^ bit);  // the plugin restarts with the new grants
        return true;
    }
    if (e.under("pkg/connections/", &tail)) {
        netOpen_ = "app:" + tail;
        navigate("sn_plugins");
        return true;
    }
    if (e.under("pkg/open/", &tail)) {
        navigate(tail);
        return true;
    }
    if (e.under("pkg/look/", &tail)) {
        if (!readOnly_) styleAsk(tail);
        return true;
    }
    if (e.under("pkg/style/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: the bar was not changed."});
            return true;
        }
        barStyle_ = tail;
        wmSendLine("SET_BAR_STYLE " + tail + " " + barEdge_);
        refreshDesktopWm();
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/clear/", &tail)) {
        if (pkgConfirm_ != "clear/" + tail) {
            pkgConfirm_ = "clear/" + tail;
            dirty_ = true;
            return true;
        }
        pkgConfirm_.clear();
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: nothing was cleared."});
            return true;
        }
        std::error_code ec;
        const fs::path dir = plugins::dataDir(tail);
        for (const auto &f : fs::directory_iterator(dir, ec)) fs::remove_all(f.path(), ec);
        notify({ec ? Notice::Error : Notice::Success, ec ? "Could not clear " + dir.string() : std::string("Cleared the plugin's data")});
        dirty_ = true;
        return true;
    }
    if (e.under("pkg/unupdate/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p || !p->preinstalled || p->image.empty()) return true;
        if (pkgConfirm_ != "unupdate/" + tail) {
            pkgConfirm_ = "unupdate/" + tail;
            dirty_ = true;
            return true;
        }
        pkgConfirm_.clear();
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: nothing was changed."});
            return true;
        }
        // Every image of that id goes (an older update would take its place otherwise); its grants,
        // settings and data stay: they are the shipped one's too.
        std::error_code ec;
        bool ok = true;
        for (const std::string &folder : plugins::image::folders())
            for (const auto &f : fs::directory_iterator(folder, ec))
                if (plugins::image::kindOf(f.path().string()) != plugins::image::Kind::None && plugins::image::idOf(f.path().string()) == tail) {
                    std::error_code e2;
                    fs::remove(f.path(), e2);
                    ok = ok && !e2;
                }
        notify({ok ? Notice::Success : Notice::Error, ok ? "Back to the preinstalled version" : std::string("Could not remove every update")});
        pkgRefresh(true);
        return true;
    }
    if (e.under("pkg/class/wipe/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p) return true;
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: nothing was changed."});
            return true;
        }
        const std::string newClass = plugins::packageClass(p->manifest, p->system);
        if (newClass.empty()) return true;
        std::error_code ec;
        fs::remove_all(plugins::dataDir(tail) + "/storage", ec);
        pkgEnabled_.load();
        pkgEnabled_.setPluginClass(tail, newClass);
        pkgEnabled_.enable(p->manifest, p->manifest.permissions);
        pkgEnabled_.save();
        const std::string msg = p->manifest.appPart.empty()
                                    ? "Storage wiped; plugin allowed as " + newClass
                                    : "KV storage wiped; run sudo stillwater-storage reset-class " + tail + " to reset its encrypted image";
        notify({ec ? Notice::Error : Notice::Success, ec ? "Could not wipe storage" : msg});
        pkgRefresh(true);
        return true;
    }
    if (e.under("pkg/class/remove/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p || p->system || p->preinstalled) return true;
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: nothing was removed."});
            return true;
        }
        const std::string name = p->manifest.name, dir = p->dir;
        pkgEnabled_.load();
        pkgEnabled_.disable(tail);  // keep publisher & class pins alongside preserved storage
        pkgEnabled_.save();
        std::error_code ec;
        if (!p->image.empty()) {
            const std::string image = p->image, view = p->dir;
            fs::remove(image, ec);
            if (!ec && !view.empty()) fs::remove_all(view, ec);
        } else {
            fs::remove_all(dir, ec);
        }
        notify({ec ? Notice::Error : Notice::Success, ec ? "Could not remove " + dir : "Removed " + name + " (storage preserved)"});
        pkgDetail_.clear();
        pkgRefresh(true);
        return true;
    }
    if (e.under("pkg/remove/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p || p->system || p->preinstalled) return true;
        if (pkgConfirm_ != "remove/" + tail) {
            pkgConfirm_ = "remove/" + tail;
            dirty_ = true;
            return true;
        }
        pkgConfirm_.clear();
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: nothing was removed."});
            return true;
        }
        const std::string name = p->manifest.name, dir = p->dir;
        pkgEnabled_.load();
        if (pkgEnabled_.enabled(tail) || !pkgEnabled_.publisher(tail).empty() || !pkgEnabled_.pluginClass(tail).empty()) {
            pkgEnabled_.disable(tail);
            pkgEnabled_.forgetPublisher(tail);  // removed with its data: the name is free again
            pkgEnabled_.forgetPluginClass(tail);
            pkgEnabled_.save();
        }
        std::error_code ec;
        if (!p->image.empty()) {
            // A package image: the file goes (its unpacked view is only a cache of it).
            const std::string image = p->image, view = p->dir;
            fs::remove(image, ec);
            if (!ec && !view.empty()) fs::remove_all(view);
        } else {
            fs::remove_all(dir, ec);
        }
        fs::remove_all(plugins::dataDir(tail));
        fs::remove(plugins::settingsPath(tail));
        plugins::downloadRemove(tail, "");
        notify({ec ? Notice::Error : Notice::Success, ec ? "Could not remove " + dir : "Removed " + name});
        pkgDetail_.clear();
        pkgRefresh(true);
        return true;
    }
    if (e.under("pkgreset/", &tail)) {
        const auto *p = pkgFind(tail);
        if (!p) return true;
        for (const auto &d : p->manifest.settings) pkgStoreValue(tail, d.key, d.def);
        if (pkgEditKey_.rfind(tail + "/", 0) == 0) focus(0);
        notify({Notice::Success, "Back to the defaults"});
        return true;
    }
    if (e.under("pkgset/", &tail)) {
        std::string id, key, rest;
        if (!splitSetting(tail, id, key, rest)) return true;
        const auto *p = pkgFind(id);
        const auto *d = p ? p->manifest.setting(key) : nullptr;
        auto *store = pkgStore(id);
        if (!d || !store) return true;
        auto v = *store->get(key);
        if (rest == "sw") v.b = !v.b;
        else if (rest.rfind("seg/", 0) == 0) v.s = rest.substr(4);
        else if (rest.rfind("radio/", 0) == 0) v.s = rest.substr(6);
        else if (rest == "dec" || rest == "inc") {
            const int dir = rest == "inc" ? 1 : -1;
            if (v.kind == plugins::Value::Integer) v.i += dir;
            else v.n = std::round((v.n + dir) * 1e6) / 1e6;
        } else return true;  // the slider and the text field come through their own paths
        pkgStoreValue(id, key, v);
        return true;
    }
    return false;
}

// A press or drag on a plugin setting's slider: shown while dragging, stored on release.
bool App::pkgSlider(const Event &e, bool commit) {
    std::string tail, id, key, rest;
    if (!e.under("pkgset/", &tail) || !splitSetting(tail, id, key, rest) || rest != "slider") return false;
    const auto *p = pkgFind(id);
    const auto *d = p ? p->manifest.setting(key) : nullptr;
    if (!d || !d->min || !d->max || readOnly_) return true;
    const bool integer = d->type == plugins::Value::Integer;
    const SliderRange r{float(*d->min), float(*d->max), integer ? 1.f : float((*d->max - *d->min) / 100.0), 0};
    double v = std::clamp(double(sliderValue(e, r)), *d->min, *d->max);
    v = integer ? double(std::llround(v)) : std::round(v * 1e4) / 1e4;
    const std::string dk = id + "/" + key;
    if (!commit) {
        pkgDrag_[dk] = v;
        dirty_ = true;
        return true;
    }
    pkgDrag_.erase(dk);
    plugins::Value val;
    val.kind = d->type;
    if (integer) val.i = std::llround(v);
    else val.n = v;
    pkgStoreValue(id, key, val);
    return true;
}

// A click in a plugin's text setting: it takes the keyboard (focus 11).
bool App::pkgTextPress(const Event &e) {
    std::string tail, id, key, rest;
    if (!e.under("pkgset/", &tail) || !splitSetting(tail, id, key, rest) || rest != "text") return false;
    auto *store = pkgStore(id);
    if (!store || readOnly_) return true;
    const auto v = store->get(key);
    if (!v) return true;
    if (focus_ != 11 || pkgEditKey_ != id + "/" + key) {
        pkgEditKey_ = id + "/" + key;
        pkgEdit_.set(v->s, monoMs());
    }
    focus(11);
    pkgEdit_.all = false;
    pkgEdit_.cursor = pkgEdit_.text.size();
    syncText();
    dirty_ = true;
    return true;
}

// Each edit of the focused text setting is stored (the interface layer passes it on).
void App::pkgTextCommit() {
    if (focus_ != 11 || readOnly_) return;
    const size_t slash = pkgEditKey_.find('/');
    if (slash == std::string::npos) return;
    const std::string id = pkgEditKey_.substr(0, slash), key = pkgEditKey_.substr(slash + 1);
    auto *store = pkgStore(id);
    if (!store) return;
    const auto v = store->get(key);
    if (!v || v->s == pkgEdit_.text) return;
    plugins::Value nv = *v;
    nv.s = pkgEdit_.text;
    if (const std::string why = store->set(key, nv); !why.empty()) notify({Notice::Error, why});
}

}  // namespace settings
