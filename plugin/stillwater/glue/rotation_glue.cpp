// The built-in screen turns with the machine (services/accelerometer.*): the picture's top is the side that is up.
//
//   when     input.conf `rotate_auto`: 0 never, 1 (as shipped) as a tablet: folded, where a switch says so, else wherever
//            there is a touchscreen; 2 always. Otherwise the screen is as Settings > Display has it, which is never
//            written over (set_monitor_transform's `passing`).
//   held     `rotate_lock`: it stays as it is until let go: 1 to 4 a quarter turn (0 to 3) more, 5 as Settings has it.
//            Only while the screen turns by itself.
//   by hand  `rotate_hand` "<1 to 4>:<monitor>": turned so while it doesn't turn by itself, sensor or none; the main monitor where
//            there is no built-in one. It ends when the screen starts to turn by itself, or Settings chooses another.
//   shortcut "rotation": a click holds it, or lets it go; else turns it back; with nothing to end it is the menu, as a right click
//            or a long press is. Auto-rotate is in that menu only where there is a sensor. The keys: shortcuts.conf actions
//            rotation, rotation_auto, rotate_*.
//   put right  a sensor the system knows wrong: `rotate_up` is the side it names while upright, `rotate_flip` that it counts
//            the other way round.
//   socket   GET_ROTATION -> EVENT:ROTATION <json> (the sensor is read for a while after: Settings shows it live),
//            ROTATION_UPRIGHT: as it is held now is upright.
//   msg      msg plugin rotation [menu]
//
// Only while our desk is on screen. The lock turns with it; the login screen stays as the last one here left it.

#include "interface.hpp"

#include "services/accelerometer.hpp"
#include "util/json.hpp"

#include <cstdlib>
#include <utility>

namespace stillwater::iface {

using svc::accel::Side;

namespace {
constexpr const char *kTurns[] = {"normal", "90", "180", "270"};
}

void Interface::rotationStart() {
    accel_ = std::make_unique<svc::accel::Reader>();
    if (accel_->fd() >= 0) accelWatch_ = host.fdWatch(accel_->fd());
    // Not before the core has said how the machine is held: a reload would turn it back and round again.
    accelTimer_ = host.timerStart(700, false);
}

void Interface::rotationStop() {
    host.fdUnwatch(std::exchange(accelWatch_, 0));
    if (accelTimer_) host.timerCancel(std::exchange(accelTimer_, 0));
    accel_.reset();  // joins its thread
}

bool Interface::rotationFdReady(ms_handle watch) {
    if (!watch || watch != accelWatch_) return false;
    if (accel_->drain()) {
        rotationSync();
        if (std::exchange(rotationSensor_, accel_->state().name) != accel_->state().name) skiaBarSync();  // the menu has Auto-rotate, or not
    }
    return true;
}

bool Interface::rotationTimer(ms_handle t) {
    if (!t || t != accelTimer_) return false;
    accelTimer_ = 0;
    accelAsked_ = false;
    if (!std::exchange(accelReady_, true)) {
        // A driver may load after us.
        if (accel_->state().name.empty()) accelTimer_ = host.timerStart(10000, false), accel_->look();
    } else if (accel_->state().name.empty()) {
        accel_->look();
    }
    rotationSync();
    return true;
}

void Interface::onPosture(uint32_t flags) {
    posture_ = flags;
    if (accel_ && accelReady_ && accel_->state().name.empty()) accel_->look();  // one that is only there when folded
    rotationSync();
}

std::string Interface::rotationPanel() const {
    for (const OutputInfo &o : world.outputs)
        if (panelConnector(o.name)) return o.name;
    return {};
}

// The monitor turned by hand.
std::string Interface::rotationTarget() const {
    if (std::string p = rotationPanel(); !p.empty()) return p;
    for (const OutputInfo &o : world.outputs)
        if (o.primary) return o.name;
    return {};
}

int Interface::rotationHand() const {
    const std::string &v = settings_.input.at("rotate_hand");
    return v.size() > 2 && v[0] >= '1' && v[0] <= '4' && v[1] == ':' && v.substr(2) == rotationTarget() ? v[0] - '0' : 0;
}

// It would turn, if not now then folded.
bool Interface::rotationAuto() const {
    const int mode = std::atoi(settings_.input.at("rotate_auto").c_str());
    return !rotationLocked() && (mode == 2 || (mode == 1 && posture_ & (MS_POSTURE_FOLDS | MS_POSTURE_TOUCH)));
}

bool Interface::rotationOn() const {
    if (!accel_ || accel_->state().name.empty() || rotationPanel().empty()) return false;
    const int mode = std::atoi(settings_.input.at("rotate_auto").c_str());
    return mode == 2 || (mode == 1 && posture_ & (posture_ & MS_POSTURE_FOLDS ? MS_POSTURE_TABLET : MS_POSTURE_TOUCH));
}

int Interface::rotationSide() const {
    if (!accel_) return svc::accel::Unsure;
    return svc::accel::corrected(accel_->state().side, std::atoi(settings_.input.at("rotate_up").c_str()), settings_.input.at("rotate_flip") == "1");
}

void Interface::rotationSync() {
    if (!accel_) return;
    const bool on = rotationOn();
    const int lock = std::atoi(settings_.input["rotate_lock"].c_str());
    if (on && !lock && accelReady_ && deskShown_ && rotationHand()) {
        settings_.input["rotate_hand"] = "0";
        saveInput();
    }
    accel_->watch(deskShown_ && accelReady_ && ((on && !lock) || accelAsked_));
    if (std::exchange(rotationWas_, on) != on) skiaBarSync();  // its shortcut says what a click does
    const std::string target = rotationTarget();
    if (!deskShown_ || target.empty()) return rotationSet_.clear();
    if (!accelReady_ || !accel_->state().looked) return;
    const auto turn = [this](const std::string &name, const std::string &how) {
        host.debug("rotation: " + how);
        host.request(R"({"type":"set_monitor_transform","name":)" + json::quote(name) + R"(,"transform":")" + how + R"(","passing":true})");
    };
    if (const std::string was = std::exchange(rotationName_, target); was != target) {
        rotationSet_.clear();
        for (const OutputInfo &o : world.outputs)
            if (o.name == was) turn(was, "saved");  // the built-in one is back: the other is as it was
    }
    std::string want = "saved";
    if (on && lock >= 1 && lock <= 4) {
        want = kTurns[lock - 1];
    } else if (on && !lock) {
        const int side = rotationSide();
        if (side < 0) return;  // flat, or not read yet: as it is
        want = kTurns[side];
    } else if (const int hand = rotationHand()) {
        want = kTurns[hand - 1];
    }
    if (want == rotationSet_) return;
    rotationSet_ = want;
    turn(target, want);
}

void Interface::rotationOutputs() {
    rotationSet_.clear();  // one that comes back is as it was saved (the core does nothing if it is as wanted)
    rotationSync();
}

void Interface::rotationChanged() {
    saveInput();
    rotationSync();
    skiaBarSync();
}

void Interface::rotationHold(bool on) {
    std::string lock = "0";
    if (on) {
        lock = "5";
        for (int i = 0; i < 4; ++i)
            if (rotationSet_ == kTurns[i]) lock = std::to_string(i + 1);
    }
    settings_.input["rotate_lock"] = lock;
}

void Interface::rotationClick(const std::string &key) {
    if (rotationOn()) rotationHold(!rotationLocked());
    else if (rotationHand()) settings_.input["rotate_hand"] = "0";
    else return rotationMenu(key);
    rotationChanged();
}

void Interface::rotationAutoToggle() {
    if (!accel_ || accel_->state().name.empty()) return host.info("rotation: no sensor");
    if (rotationAuto()) {
        rotationHold(true);
    } else {
        rotationHold(false);
        // One with no switch and no touchscreen isn't a tablet: only always is on there.
        std::string &mode = settings_.input["rotate_auto"];
        if (!(posture_ & (MS_POSTURE_FOLDS | MS_POSTURE_TOUCH))) mode = "2";
        else if (mode == "0") mode = "1";
    }
    rotationChanged();
}

void Interface::rotationTurn(int quarter) {
    const std::string n = std::to_string(quarter + 1);
    const bool on = rotationOn();
    if (on || rotationLocked()) settings_.input["rotate_lock"] = n;  // it stays so, folded or open
    if (!on) settings_.input["rotate_hand"] = rotationSaved_ == quarter ? "0" : n + ":" + rotationTarget();
    rotationChanged();
}

void Interface::rotationSaid(const std::string &name) {
    if (name == rotationTarget() && rotationHand()) settings_.input["rotate_hand"] = "0", saveInput(), skiaBarSync();
    if (name == rotationTarget() && !rotationOn()) rotationSet_.clear();
}


#ifdef MYSHELL_HAVE_SKIA
void Interface::rotationMenu(const std::string &key) {
    if (!rotationMenu_ || rotationTarget().empty()) return;
    if (accel_ && accelReady_ && accel_->state().name.empty()) accel_->look();
    // How it is now: what Settings has, while nothing else is asked for.
    rotationNow_ = -1;
    for (const std::string &line : host.request(R"({"type":"get_monitors"})")) {
        const auto v = json::parse(line);
        const auto *all = v.get("monitors");
        if (!all) continue;
        for (const auto &m : all->a)
            if (m.str("name") == rotationTarget())
                for (int i = 0; i < 4; ++i)
                    if (m.str("transform") == kTurns[i]) rotationNow_ = i;
    }
    if (rotationSet_ == "saved") rotationSaved_ = rotationNow_;
    skiaBarSync();
    rotationMenu_->toggle(skiaBar_ ? skiaBar_->launch(key.empty() ? overflowKey() : key) : ui::hero::Launch{});
}

void Interface::rotationMenuSync(const ui::PopoutFrame &frame) {
    if (!gpu_) return;
    if (!rotationMenu_) {
        rotationMenu_ = std::make_unique<ui::ShortcutMenu>(host, *gpu_);
        rotationMenu_->setHandler([this](const std::string &id) {
            if (id == "auto") rotationAutoToggle();
            else rotationTurn(std::atoi(id.c_str()));
        });
    }
    ui::ShortcutMenuConfig c;
    c.frame() = frame;
    if (accel_ && !accel_->state().name.empty() && !rotationPanel().empty()) c.rows.push_back({"auto", "screen_rotation", "Auto-rotate", true, rotationAuto()});
    static constexpr const char *kNames[] = {"Upright", "Left side up", "Upside down", "Right side up"};
    static constexpr const char *kIcons[] = {"arrow_upward", "arrow_back", "arrow_downward", "arrow_forward"};
    const bool turning = rotationOn() && !rotationLocked();
    for (int i = 0; i < 4; ++i) c.rows.push_back({std::to_string(i), kIcons[i], kNames[i], !turning, i == rotationNow_});
    rotationMenu_->update(c);
    rotationMenu_->setGlass(popoutGlass(frame.theme, rotationMenu_->box()));
}
#else
void Interface::rotationMenu(const std::string &) {}
#endif

bool Interface::rotationLocked() const { return settings_.input.at("rotate_lock") != "0"; }

std::string Interface::rotationJson() const {
    const auto flag = [](bool b) { return b ? "true" : "false"; };
    const auto st = accel_ ? accel_->state() : svc::accel::Reader::State{};
    return R"({"sensor":)" + json::quote(st.name) + R"(,"axes":)" + std::to_string(st.axes) + R"(,"panel":)" + json::quote(rotationPanel()) + R"(,"folds":)" +
           flag(posture_ & MS_POSTURE_FOLDS) + R"(,"tablet":)" + flag(posture_ & MS_POSTURE_TABLET) + R"(,"touch":)" + flag(posture_ & MS_POSTURE_TOUCH) + R"(,"turns":)" +
           flag(rotationOn()) + R"(,"locked":)" + flag(rotationLocked()) + R"(,"auto":)" + flag(rotationAuto()) + R"(,"hand":)" + std::to_string(rotationHand()) + R"(,"side":)" + std::to_string(rotationSide()) + R"(,"set":")" + rotationSet_ + "\"}";
}

void Interface::rotationCommand(ms_handle conn, const std::string &cmd) {
    if (cmd == "GET_ROTATION") {
        accelAsked_ = true;
        if (accelReady_) {  // read for some seconds more
            if (accelTimer_) host.timerCancel(accelTimer_);
            accelTimer_ = host.timerStart(5000, false);
        }
        rotationSync();
        reply(conn, "EVENT:ROTATION " + rotationJson());
    } else if (accel_ && accel_->state().side != svc::accel::Unsure) {
        settings_.input["rotate_up"] = std::to_string(int(accel_->state().side));
        saveInput();
        rotationSync();
        reply(conn, "EVENT:ROTATION " + rotationJson());
    }
}

}  // namespace stillwater::iface
