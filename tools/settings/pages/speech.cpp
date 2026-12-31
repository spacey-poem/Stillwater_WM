// Input > Speech: reading out and dictation (docs/speech.md). It writes speech.conf (speech/config.hpp), which the interface, stillwater-reader
// and stillwater-dictate go by; the voices and "Try it" are asked of the speech service here, on threads of their own.

#include "app.hpp"

#include <cmath>
#include <cstdlib>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;
namespace sp = stillwater::speech;

namespace {
constexpr size_t kMostVoices = 14;
constexpr float kRow = 62.f, kSlide = 98.f;

// The session's language, "de": whose voices are offered.
std::string ourLanguage() {
    for (const char *k : {"LC_ALL", "LC_MESSAGES", "LANG"})
        if (const char *v = std::getenv(k); v && *v) return std::string(v).substr(0, 2) == "C" || std::string(v) == "POSIX" || std::string(v).rfind("C.", 0) == 0 ? "en" : std::string(v).substr(0, 2);
    return "en";
}
std::string voiceName(const std::string &v) { return v.substr(0, v.find('\t')); }
std::string voiceLanguage(const std::string &v) {
    const size_t t = v.find('\t');
    return t == std::string::npos ? std::string() : v.substr(t + 1);
}
std::string trimmed(const std::string &s) {
    const size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
}  // namespace

void App::speechShown() {
    speech_.cfg = sp::load();
    speech_.installed = sp::Speaker::installed();
    speech_.open = false;
    speechEngine_.set(speech_.cfg.engine, monoMs()), speechModel_.set(speech_.cfg.model, monoMs()), speechLanguage_.set(speech_.cfg.language, monoMs());
}

bool App::speechSave(const sp::Config &c) {
    if (readOnly_) return notify({Notice::Info, "Read-only mode: nothing was saved."}), false;
    if (!sp::save(c)) return notify({Notice::Error, "Could not write speech.conf"}), false;
    speech_.cfg = c;
    dirty_ = true;
    return true;
}

void App::speechVoices() {
    if (speech_.job) return;
    speech_.job = std::make_shared<SpeechState::Job>();
    std::thread([job = speech_.job, wake = pickerFd_] {
        job->voices = sp::Speaker::voices();
        job->done = true;
        const uint64_t one = 1;
        (void)!::write(wake, &one, sizeof one);
    }).detach();
}

void App::speechDone() {
    if (!speech_.job || !speech_.job->done) return;
    const std::string us = ourLanguage();
    speech_.voices.clear();
    for (const std::string &v : speech_.job->voices)
        if (speech_.voices.size() < kMostVoices && voiceLanguage(v).rfind(us, 0) == 0) speech_.voices.push_back(v);
    speech_.asked = true;
    speech_.job.reset();
    dirty_ = true;
}

// A level as it is dragged or stepped; written when it is let go.
bool App::speechSlider(const Event &e, bool commit) {
    std::string tail;
    if (!e.under("speech/slider/", &tail)) return false;
    if (readOnly_) return true;
    const size_t tick = tail.find("/tick/");
    const int v = tick != std::string::npos ? std::clamp(std::atoi(tail.c_str() + tick + 6), -100, 100) : int(std::lround(sliderValue(e, {-100.f, 100.f, 5.f, 0.f})));
    tail = tail.substr(0, tick);
    int &to = tail == "rate" ? speech_.cfg.rate : tail == "pitch" ? speech_.cfg.pitch : speech_.cfg.volume;
    to = v;
    if (commit || tick != std::string::npos) speechSave(speech_.cfg);
    dirty_ = true;
    return true;
}

bool App::speechEvent(const Event &e) {
    std::string tail;
    if (!e.under("speech/", &tail)) return false;
    if (tail.rfind("slider/", 0) == 0) return speechSlider(e, true);
    sp::Config c = speech_.cfg;
    if (tail == "reader" || tail == "reader/sw") c.reader = !c.reader, speechSave(c);
    else if (tail == "voice") {
        if ((speech_.open = !speech_.open) && !speech_.asked) speechVoices();
    } else if (e.under("speech/voice/", &tail)) {
        const size_t i = size_t(std::atoi(tail.c_str()));
        c.voice = tail == "default" ? "" : i < speech_.voices.size() ? voiceName(speech_.voices[i]) : c.voice;
        speechSave(c);
    } else if (tail == "try") {
        if (!speaker_) speaker_ = std::make_unique<sp::Speaker>("settings", [wake = pickerFd_] {
            const uint64_t one = 1;
            (void)!::write(wake, &one, sizeof one);
        });
        speaker_->settings(speech_.cfg);
        speaker_->say("This is how things are read out to you.");
    } else if (tail == "agent" || tail == "agent/sw") c.agent = !c.agent, speechSave(c);
    else if (tail == "agent_listen" || tail == "agent_listen/sw") c.agentListen = !c.agentListen, speechSave(c);
    else if (tail == "engine") focus(23);
    else if (tail == "model") focus(24);
    else if (tail == "language") focus(25);
    else if (tail == "save") {
        c.engine = trimmed(speechEngine_.text), c.model = trimmed(speechModel_.text), c.language = trimmed(speechLanguage_.text);
        if (c.language.empty()) c.language = "auto";
        if (speechSave(c)) focus(0);
    }
    dirty_ = true;
    return true;
}

void App::speechPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const sp::Config &c = speech_.cfg;
    const float ix = x + 16.f, iw = w - 32.f;
    const auto divider = [&](float yy) { fill(ui_, {ix, yy, iw, 1.f}, 0, fade(P.outlineVariant, 0.55f)); };
    const auto paragraph = [&](const std::string &words) {
        y = lines(ui_, wrap(ui_, words, type::bodyMedium, w - 8.f, 6), x + 4.f, y + 16.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;
    };

    section("speech", "Reading out", x, y, w);
    const std::string fault = !speech_.installed ? "Speech Dispatcher isn't installed (the package speech-dispatcher)" : speaker_ ? speaker_->fault() : "";
    const bool can = speech_.installed && !readOnly_;
    const size_t voices = speech_.open ? 1 + speech_.voices.size() : 0;
    card({x, y, w, 8.f + kRow + 1.f + kRow + float(voices) * 48.f + 3.f * (1.f + kSlide) + 58.f});
    float at = y + 4.f;
    const Box sw = listRow(ui_, "speech/reader", {x + 4.f, at, w - 8.f, kRow},
                           {.icon = "record_voice_over", .text = "Screen reader", .supportingText = fault.empty() ? "Says what has the keyboard, and where the text cursor goes \u00b7 Super+Alt+S" : fault,
                            .zoomHover = true, .enabled = can, .trailingWidth = 64.f, .flags = kClick});
    toggleSwitch(ui_, "speech/reader/sw", sw.x, sw.cy() - kSwitchH / 2.f, c.reader, can, false);
    at += kRow;
    divider(at), at += 1.f;
    listRow(ui_, "speech/voice", {x + 4.f, at, w - 8.f, kRow},
            {.icon = "graphic_eq", .text = "Voice", .supportingText = c.voice.empty() ? "The speech service's default" : c.voice,
             .trailingText = speech_.open && !speech_.asked ? "Asking\u2026" : "", .trailingIcon = speech_.open ? "expand_less" : "expand_more", .zoomHover = true, .enabled = can, .flags = kClick});
    at += kRow;
    for (size_t i = 0; i < voices; ++i) {
        const std::string name = i ? voiceName(speech_.voices[i - 1]) : "";
        listRow(ui_, "speech/voice/" + (i ? std::to_string(i - 1) : std::string("default")), {x + 40.f, at, w - 44.f, 48.f},
                {.text = i ? name : "Default", .trailingText = i ? voiceLanguage(speech_.voices[i - 1]) : "", .trailingIcon = name == c.voice ? "check" : "", .flags = kClick});
        at += 48.f;
    }
    const auto slider = [&](const std::string &id, const char *title, const char *desc, int v) {
        divider(at), at += 1.f;
        text(ui_, title, ix, at + 24.f, type::bodyLarge, P.colorOnSurface);
        text(ui_, (v > 0 ? "+" : "") + std::to_string(v), ix + iw, at + 24.f, type::bodyMedium, P.colorOnSurfaceVariant, Align::Right);
        label(ui_, desc, {ix, at + 30.f, iw, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
        seekBar(ui_, "speech/slider/" + id, {ix, at + 56.f, iw, 26.f}, {.range = {-100.f, 100.f, 5.f, float(v)}, .enabled = can});
        at += kSlide;
    };
    slider("rate", "Speed", "0 is the voice's own", c.rate);
    slider("pitch", "Pitch", "Lower or higher than the voice's own", c.pitch);
    slider("volume", "Loudness", "Beside the volume of everything else", c.volume);
    pillButton(ui_, "speech/try", ix, at + 6.f, {.text = "Try it", .icon = "volume_up", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = speech_.installed});
    y = at + 58.f + 8.f;
    paragraph("A window's text can be read aloud too, from any app: give \"Read the window aloud\" a key in Settings > Keyboard > Shortcuts.");

    section("dictation", "Dictation", x, y, w);
    const std::string engine = sp::programAt(c.engine);
    const bool edited = trimmed(speechEngine_.text) != c.engine || trimmed(speechModel_.text) != c.model || trimmed(speechLanguage_.text) != c.language;
    const bool model = !c.model.empty() && ::access(c.model.c_str(), R_OK) == 0;
    const std::string note = edited ? "Not saved yet." : engine.empty() ? "The engine isn't installed: " + (c.engine.empty() ? std::string("none is chosen") : c.engine) : !model ? (c.model.empty() ? "Choose the file with its model." : "The model can't be read.") : "Ready.";
    card({x, y, w, 14.f + 3.f * 62.f + 40.f + 12.f + 25.f + 4.f});
    at = y + 14.f;
    const auto field = [&](const char *id, const char *name, Box &box, LineEdit &edit, int f, const std::string &hint) {
        label(ui_, name, {ix, at, iw, 18.f}, type::labelMedium, P.colorOnSurfaceVariant);
        box = {ix, at + 19.f, iw, 38.f};
        auto shown = edit;
        if (focus_ == f && !preedit_.empty()) shown.text.insert(shown.cursor, preedit_);
        textField(ui_, id, box, shown, {.placeholder = hint, .focused = focus_ == f});
        if (focus_ == f) preedit(box, edit, false);
        at += 62.f;
    };
    field("speech/engine", "Engine", speechEngineBox_, speechEngine_, 23, "whisper-cli, or the path of a program with its options");
    field("speech/model", "Model", speechModelBox_, speechModel_, 24, "The path of a model file, ggml-base.bin");
    field("speech/language", "Language", speechLanguageBox_, speechLanguage_, 25, "auto, or en, de, fr...");
    pillButton(ui_, "speech/save", ix, at + 2.f, {.text = "Save", .variant = PillVariant::Filled, .zoomHover = true, .enabled = edited && !readOnly_});
    at += 48.f;
    label(ui_, elided(ui_, note, type::bodySmall, iw), {ix, at - 2.f, iw, 20.f}, type::bodySmall, edited ? P.colorOnSurfaceVariant : engine.empty() || !model ? P.errorColor : P.primary);
    y += 14.f + 3.f * 62.f + 40.f + 12.f + 25.f + 4.f + 12.f;
    paragraph("What you say is typed into the window you began in. It is made into text on this computer: the sound isn't kept, and goes nowhere. Give \"Dictate\" a key in Settings > Keyboard > Shortcuts.");

    // The web agent's questions and answers (docs/web-agent.md "Talking with it").
    section("agent_speech", "The agent", x, y, w);
    const bool hears = !engine.empty() && model;
    card({x, y, w, 8.f + 2.f * kRow + 1.f});
    at = y + 4.f;
    const auto toggle = [&](const std::string &id, const char *icon, const char *name, const std::string &sub, bool on, bool enabled) {
        const Box slot = listRow(ui_, id, {x + 4.f, at, w - 8.f, kRow}, {.icon = icon, .text = name, .supportingText = sub, .zoomHover = true, .enabled = enabled, .trailingWidth = 64.f, .flags = kClick});
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, on, enabled, false);
        at += kRow;
    };
    toggle("speech/agent", "smart_toy", "Say what it asks and answers", "The screen reader does so anyway", c.agent, can);
    divider(at), at += 1.f;
    toggle("speech/agent_listen", "mic", "Listen for your answer", hears ? "After a question the microphone goes on by itself" : "Needs a dictation engine and its model, above", c.agentListen, hears && !readOnly_);
    y += 8.f + 2.f * kRow + 1.f + 12.f;
    paragraph("What you said is sent after a short silence. Click or type on its card first to change it. Say \"stop\" to stop the agent.");
}

}  // namespace settings
