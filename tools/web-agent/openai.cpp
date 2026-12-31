// A model behind a server that speaks OpenAI's chat completions (OpenAI, OpenRouter, llama.cpp, Ollama, vLLM, LM Studio ...)
// or Google's native Gemini API (generativelanguage.googleapis.com/v1beta, which also serves Gemma 4).
// The key is in the person's keyring by the server's origin, so another address never gets it; a redirect isn't followed for the
// same reason. Only this program reads it: Settings hands it over (--key set) and can ask whether there is one.
#include "brain.hpp"

#include "net/client.hpp"
#include "plugins/sealed_settings.hpp"
#include "util/agent_model.hpp"
#include "util/json.hpp"

#include <curl/curl.h>
#include <libsecret/secret.h>

#include "util/curl_compat.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <thread>

namespace json = stillwater::json;
namespace am = stillwater::agent_model;
namespace sealed = stillwater::sealed;

namespace {

constexpr size_t kMost = 1u << 20;
constexpr long kSeconds = 180;       // a model on this computer may take its time
constexpr long kRemoteSeconds = 60;  // don't stall for 3 minutes on one hung remote API call
constexpr long kClearSeconds = 5;    // wiping a local server's KV cache shouldn't stall the start
constexpr auto kGemmaGap = std::chrono::seconds(4);  // Google AI Studio free tier: ~15 RPM spacing for Gemma
constexpr int kMaxRateWaits = 3;
constexpr long kMaxRetrySec = 65;   // a rolling minute window; anything longer is likely a daily quota

const SecretSchema *schema() {
    static const SecretSchema s = {"dev.stillwater.AgentKey", SECRET_SCHEMA_NONE, {{"server", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
                                   0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    return &s;
}

std::string told(GError *e) {
    const std::string s = e && e->message ? e->message : "";
    if (e) g_error_free(e);
    return s;
}

size_t take(char *data, size_t, size_t n, void *to) {
    auto &s = *static_cast<std::string *>(to);
    if (s.size() + n > kMost) return 0;
    s.append(data, n);
    return n;
}

// The one object in what a model wrote: round it may be thoughts, words or a code fence.
json::Value object(std::string s) {
    if (const size_t t = s.rfind("</think>"); t != std::string::npos) s.erase(0, t + 8);
    for (size_t from = s.find('{'); from != std::string::npos; from = s.find('{', from + 1)) {
        int deep = 0;
        bool in = false;
        for (size_t i = from; i < s.size(); ++i) {
            if (in) {
                if (s[i] == '\\') ++i;
                else if (s[i] == '"') in = false;
            } else if (s[i] == '"') in = true;
            else if (s[i] == '{') ++deep;
            else if (s[i] == '}' && --deep == 0) {
                const json::Value v = json::parse(std::string_view(s).substr(from, i - from + 1));
                if (v.isObject() && !v.str("act").empty()) return v;
                break;
            }
        }
    }
    return {};
}

class OpenAi : public Brain {
public:
    OpenAi(std::string url, std::string model, std::string key) : url_(std::move(url)), model_(std::move(model)), key_(std::move(key)) {
        while (!url_.empty() && url_.back() == '/') url_.pop_back();
        root_ = url_;
        am::Server server;
        const bool ok = am::readUrl(url_, server).empty();
        local_ = ok && server.local;
        gemini_ = ok && isGeminiUrl(url_, server);
        if (gemini_) {
            if (url_.size() > 7 && url_.compare(url_.size() - 7, 7, "/models") == 0) url_.resize(url_.size() - 7);
            if (url_ == server.origin) url_ += "/v1beta";
            std::string id = model_;
            if (id.rfind("models/", 0) == 0) id.erase(0, 7);
            url_ += "/models/" + id + ":generateContent";
        } else {
            if (root_.size() > 3 && root_.compare(root_.size() - 3, 3, "/v1") == 0) root_.resize(root_.size() - 3);
            url_ += "/chat/completions";
        }
        curl_global_init(CURL_GLOBAL_DEFAULT);
    }
    ~OpenAi() override {
        std::fill(key_.begin(), key_.end(), '\0');
        if (in_ > 0) std::fprintf(stderr, "(the model read %.0f and wrote %.0f tokens)\n", in_, out_);
    }

    Choice next(const std::string &task, const std::vector<std::string> &before, const Seen &seen, bool pictures) override {
        if (local_ && !gemini_ && !cleared_) {
            cleared_ = true;
            clearCache();
        }
        const std::string say = question(task, before, seen, pictures);
        const std::string baseSys = systemWords(pictures);
        const std::string sysWithSchema = baseSys + "\n\nAnswer with one JSON object and nothing else, of this schema: " + choiceSchema();
        Choice c;
        int rateWaits = 0;
        const long timeout = local_ ? kSeconds : kRemoteSeconds;
        for (int tries = 0; tries < 2;) {
            if (gemini_ && hasWord(model_, "gemma") && hasLastRequest_) {
                const auto nextAt = lastRequest_ + kGemmaGap;
                if (const auto now = std::chrono::steady_clock::now(); now < nextAt)
                    std::this_thread::sleep_until(nextAt);
            }
            c = {};
            // Only embed the schema text when the server isn't already given it via responseJsonSchema / json_schema.
            const std::string &sys = form_ == 0 ? baseSys : sysWithSchema;
            std::string head;
            if (gemini_) {
                std::string parts = "{\"text\":" + json::quote(say) + "}";
                if (!seen.image.empty())
                    parts += ",{\"inlineData\":{\"mimeType\":\"image/png\",\"data\":\"" + base64(seen.image) + "\"}}";
                head = "{\"systemInstruction\":{\"parts\":[{\"text\":" + json::quote(sys) + "}]},\"contents\":[{\"role\":\"user\",\"parts\":[" + parts + "]}]";
            } else {
                std::string content = json::quote(say);
                if (!seen.image.empty())
                    content = "[{\"type\":\"text\",\"text\":" + content + "},{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64," + base64(seen.image) + "\"}}]";
                head = "{\"model\":" + json::quote(model_) + ",\"stream\":false,\"messages\":[{\"role\":\"system\",\"content\":" +
                       json::quote(sys) + "},{\"role\":\"user\",\"content\":" + content + "}]";
            }
            // Not every server knows how to be held to a form: each less strict way is tried once.
            const std::string form = gemini_
                                         ? (form_ == 0   ? ",\"generationConfig\":{\"maxOutputTokens\":512,\"responseMimeType\":\"application/json\",\"responseJsonSchema\":" + choiceSchema() + "}"
                                            : form_ == 1 ? ",\"generationConfig\":{\"maxOutputTokens\":512,\"responseMimeType\":\"application/json\"}"
                                                         : "")
                                         : (form_ == 0   ? ",\"response_format\":{\"type\":\"json_schema\",\"json_schema\":{\"name\":\"act\",\"schema\":" + choiceSchema() + "}}"
                                            : form_ == 1 ? ",\"response_format\":{\"type\":\"json_object\"}"
                                                         : "");
            const bool noCache = local_ && !gemini_ && fresh_ && cacheParam_;
            const std::string cache = noCache ? ",\"cache_prompt\":false" : "";
            long status = 0, retrySec = -1;
            const std::string body = head + form + cache + "}";
            const std::string got = request(url_, &body, timeout, status, c.error, &retrySec);
            lastRequest_ = std::chrono::steady_clock::now();
            hasLastRequest_ = true;
            if (!c.error.empty() && (status == 400 || status == 422)) {
                if (noCache && (hasWord(c.error, "cache_prompt") || form_ == 2)) {
                    cacheParam_ = false;
                    continue;
                }
                if (form_ < 2) {
                    ++form_;
                    continue;
                }
            }
            if (!c.error.empty()) {
                if (status == 429) {
                    const bool daily = hasWord(c.error, "per day") || hasWord(c.error, "perday") || hasWord(c.error, "daily");
                    if (daily || retrySec > kMaxRetrySec || rateWaits >= kMaxRateWaits) return c;
                    const long wait = retrySec >= 0 ? std::max(1L, retrySec) : (10L << rateWaits);
                    ++rateWaits;
                    std::fprintf(stderr, "(rate limited, waiting %lds...)\n", wait);
                    std::this_thread::sleep_for(std::chrono::seconds(wait));
                    continue;
                }
                if (status >= 500 || status == 0) {
                    ++tries;
                    continue;
                }
                return c;  // the key, the address or the name is wrong: again would be the same
            }
            fresh_ = false;
            ++tries;
            const json::Value v = json::parse(got);
            std::string words;
            if (gemini_) {
                if (const json::Value *u = v.get("usageMetadata")) in_ += u->num("promptTokenCount"), out_ += u->num("candidatesTokenCount");
                const json::Value *cands = v.get("candidates");
                const json::Value *content = cands && !cands->a.empty() ? cands->a[0].get("content") : nullptr;
                if (const json::Value *parts = content ? content->get("parts") : nullptr; parts && parts->isArray())
                    for (const json::Value &p : parts->a) {
                        const json::Value *thought = p.get("thought");
                        if (thought && thought->kind == json::Value::Bool && thought->b) continue;
                        words += p.str("text");
                    }
            } else {
                if (const json::Value *u = v.get("usage")) in_ += u->num("prompt_tokens"), out_ += u->num("completion_tokens");
                const json::Value *choices = v.get("choices");
                const json::Value *m = choices && !choices->a.empty() ? choices->a[0].get("message") : nullptr;
                words = m ? m->str("content") : "";
            }
            const json::Value act = object(words);
            if (act.isObject()) return chosen(act);
            c.error = "the model gave no choice: " + (words.empty() ? std::string("(nothing)") : clean(words));
        }
        return c;
    }

private:
    static bool isGeminiUrl(const std::string &base, const am::Server &server) {
        if (server.host == "generativelanguage.googleapis.com")
            return base.size() < 7 || base.compare(base.size() - 7, 7, "/openai") != 0;
        return std::getenv("STILLWATER_AGENT_TEST_GEMINI") && base.size() >= 7 && base.compare(base.size() - 7, 7, "/v1beta") == 0;
    }

    static bool hasWord(const std::string &haystack, const char *needle) {
        std::string low = haystack;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        return low.find(needle) != std::string::npos;
    }

    // Best-effort KV cache erase for llama.cpp servers before the first turn of a task so a prior task's cache doesn't overflow context.
    void clearCache() {
        long status = 0;
        std::string why;
        const std::string got = request(root_ + "/slots", nullptr, kClearSeconds, status, why);
        if (status != 200) return;
        const json::Value slots = json::parse(got);
        if (!slots.isArray()) return;
        int erased = 0;
        const std::string empty = "{}";
        for (const json::Value &slot : slots.a) {
            if (!slot.isObject()) continue;
            const json::Value *id = slot.get("id");
            if (!id || id->kind != json::Value::Number || id->n < 0 || id->n > 1024 || std::floor(id->n) != id->n) continue;
            if (const json::Value *busy = slot.get("is_processing"); busy && busy->kind == json::Value::Bool && busy->b) continue;
            long s2 = 0;
            std::string err2;
            request(root_ + "/slots/" + std::to_string(int(id->n)) + "?action=erase", &empty, kClearSeconds, s2, err2);
            if (s2 == 200) ++erased;
        }
        if (erased > 0) std::fprintf(stderr, "(cleared KV cache for %d %s)\n", erased, erased == 1 ? "slot" : "slots");
    }

    // For a terminal and Settings: one plain line.
    static std::string clean(std::string s) {
        s = s.substr(0, 200);
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80) s.pop_back();
        if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xc0) s.pop_back();
        for (char &c : s)
            if (static_cast<unsigned char>(c) < ' ' || c == 0x7f) c = ' ';
        return s;
    }

    static long parseRetryDelay(const json::Value &v) {
        const json::Value *e = v.get("error");
        const json::Value *details = e && e->isObject() ? e->get("details") : nullptr;
        if (!details || !details->isArray()) return -1;
        for (const json::Value &d : details->a) {
            const std::string s = d.str("retryDelay");
            if (s.empty()) continue;
            char *end = nullptr;
            const double val = std::strtod(s.c_str(), &end);
            if (end != s.c_str() && std::isfinite(val) && val >= 0) return long(std::ceil(val));
        }
        return -1;
    }

    std::string request(const std::string &targetUrl, const std::string *body, long timeoutSec, long &status, std::string &why, long *retrySec = nullptr) {
        if (retrySec) *retrySec = -1;
        std::string got;
        CURL *c = curl_easy_init();
        if (!c) return why = "out of memory", "";
        curl_slist *h = nullptr;
        if (body) h = curl_slist_append(h, "Content-Type: application/json");
        h = curl_slist_append(h, "Expect:");
        if (!key_.empty()) h = curl_slist_append(h, ((gemini_ ? "x-goog-api-key: " : "Authorization: Bearer ") + key_).c_str());
        curl_easy_setopt(c, CURLOPT_URL, targetUrl.c_str());
        stillwater::curl::httpOnly(c);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
        curl_easy_setopt(c, CURLOPT_HEADEROPT, long(CURLHEADER_SEPARATE));  // a proxy on the way gets no key
        if (body) {
            curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(body->size()));
            curl_easy_setopt(c, CURLOPT_POSTFIELDS, body->c_str());
        }
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, take);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &got);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, timeoutSec > kClearSeconds ? 15L : 2L);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, timeoutSec);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        am::Server server;
        am::readUrl(targetUrl, server);
        {
            stillwater::net::Via via(c, "agent.model");
            const CURLcode rc = curl_easy_perform(c);
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
#ifdef CURLINFO_RETRY_AFTER
            if (retrySec && status == 429) {
                curl_off_t after = 0;
                if (curl_easy_getinfo(c, CURLINFO_RETRY_AFTER, &after) == CURLE_OK && after > 0) *retrySec = long(after);
            }
#endif
            if (rc != CURLE_OK) {
                why = via.refusal();
                why = server.host + (why.empty() ? std::string(": ") + curl_easy_strerror(rc) : ": " + why);
                status = 0;
            }
            via.done(rc);
        }
        curl_slist_free_all(h);
        curl_easy_cleanup(c);
        if (!why.empty()) return {};
        if (status == 200) return got;
        const json::Value v = json::parse(got);
        if (retrySec && status == 429 && *retrySec < 0) *retrySec = parseRetryDelay(v);
        const json::Value *e = v.get("error");
        const std::string said = clean(e && e->isObject() ? e->str("message") : e ? e->s : v.str("message"));
        why = server.host + ": " +
              (status == 401 || status == 403 ? key_.empty() ? "it wants a key" : "it doesn't take the key"
               : status == 404                ? "no such model or address"
               : status >= 300 && status < 400 ? "it sends on to another address: enter that one"
                                               : "error " + std::to_string(status)) +
              (said.empty() ? "" : " (" + said + ")");
        return {};
    }

    std::string url_, root_, model_, key_;
    bool local_ = false, gemini_ = false, cleared_ = false, fresh_ = true, cacheParam_ = true, hasLastRequest_ = false;
    std::chrono::steady_clock::time_point lastRequest_{};
    int form_ = 0;
    double in_ = 0, out_ = 0;
};

}  // namespace

namespace {

// The keys, sealed for this program alone: "<origin> <key>" lines. In the keyring any program of the person's could read them, or put one of its own there.
constexpr const char *kKeys = "agent-key";

std::string without(const std::string &all, const std::string &origin, std::string *its = nullptr) {
    std::istringstream in(all);
    std::string out;
    for (std::string l; std::getline(in, l);) {
        if (l.compare(0, origin.size() + 1, origin + " ") != 0) out += l + "\n";
        else if (its) *its = l.substr(origin.size() + 1);
    }
    return out;
}

bool ringSet(const std::string &origin, const std::string &key, std::string &why) {
    GError *e = nullptr;
    if (key.empty()) secret_password_clear_sync(schema(), nullptr, &e, "server", origin.c_str(), nullptr);
    else secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, ("Agent key for " + origin).c_str(), key.c_str(), nullptr, &e, "server", origin.c_str(), nullptr);
    why = told(e);
    return why.empty();
}

std::string ringOf(const std::string &origin, std::string &why) {
    GError *e = nullptr;
    gchar *s = secret_password_lookup_sync(schema(), nullptr, &e, "server", origin.c_str(), nullptr);
    why = told(e);
    std::string out = s ? s : "";
    if (s) secret_password_free(s);
    return out;
}

}  // namespace

bool keySet(const std::string &origin, const std::string &key, std::string &why) {
    if (!sealed::there()) return ringSet(origin, key, why);
    std::string all;
    if (sealed::read(kKeys, "", all, why) == sealed::Got::Shut) return false;
    return sealed::write(kKeys, "", without(all, origin) + (key.empty() ? "" : origin + " " + key + "\n"), why);
}

std::string keyOf(const std::string &origin, std::string &why) {
    if (const char *k = std::getenv("STILLWATER_AGENT_KEY")) return k;  // where there is no keyring
    if (!sealed::there()) return ringOf(origin, why);
    std::string all, key;
    const sealed::Got got = sealed::read(kKeys, "", all, why);
    if (got == sealed::Got::Ok) return without(all, origin, &key), key;
    if (got == sealed::Got::Shut) return {};
    // The first time: from the keyring, where it was. Never again after that.
    std::string no;
    if (key = ringOf(origin, no); !key.empty() && keySet(origin, key, why)) ringSet(origin, "", no);
    return key;
}

bool keyOk(const std::string &key) {
    return key.size() <= 4096 && key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~+/=:|@!$%*") == std::string::npos;
}

Brain *openAiBrain(const std::string &url, const std::string &model, const std::string &key) { return new OpenAi(url, model, key); }
