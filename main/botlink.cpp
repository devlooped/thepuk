#include "botlink.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include "audio.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "httpc.h"
#include "provider.h"
#include "settings.h"
#include "util.h"

static const char* TAG = "botlink";
#ifndef THEPUK_NO_CLASSIC_FALLBACK
// These tasks never write flash, so their stacks can live in PSRAM; internal RAM is left for Wi-Fi, DMA and the
// display (on the board, internal stacks for all of them left Wi-Fi without memory at boot).
static constexpr UBaseType_t STACK_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#endif

namespace botlink {

#ifndef THEPUK_NO_CLASSIC_FALLBACK
void classic_feed(const int16_t* pcm, size_t n);  // below; also used by the voice-call fallback
#endif

namespace {

#ifndef THEPUK_NO_CLASSIC_FALLBACK
constexpr int RATE = audio::RATE;
constexpr int STT_RATE = 16000;
constexpr uint32_t IGNORE_MS = 250;          // the listen chime
constexpr uint32_t VOICED_MS = 200;          // speech needed before "heard"
constexpr uint32_t END_SILENCE_MS = 900;     // silence that ends the utterance
constexpr uint32_t PREROLL_MS = 400;         // audio kept before the detected speech start
constexpr uint32_t EARLY_MS = 2000;          // speech detected this soon keeps everything after the chime
constexpr size_t MAX_SAMPLES = RATE * 30;    // longest utterance
constexpr size_t IDLE_KEEP = RATE * 1;       // before speech, only the last second is kept...
constexpr size_t IDLE_TRIM_AT = RATE * 3;    // ...trimmed whenever this much has piled up
constexpr float MIN_THRESHOLD = 400;         // RMS (int16) that always counts as quiet
constexpr float MAX_FLOOR = 1000;
constexpr size_t FIRST_CHUNK = 220;          // first TTS request: short, for a fast first word
constexpr size_t CHUNK = 600;
constexpr const char* XAI = "https://api.x.ai/v1";
#endif

Handler s_handler;
std::atomic<uint32_t> s_turn{0};
#ifndef THEPUK_NO_CLASSIC_FALLBACK
QueueHandle_t s_stt_q, s_turn_q, s_say_q;
#else
bool s_inited = false;
#endif

// Turn hand-off (s_mu).
std::mutex s_mu;
Bot s_bot;
uint32_t s_seq = 0;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
enum class Stt { Waiting, Ready, Abort } s_stt = Stt::Waiting;
std::string s_prompt;
std::string s_heard_lang;  // language the user spoke this turn, as reported by STT
#endif
std::atomic<bool> s_rt{false};  // the current turn runs on the voice call
// The provider whose voice session has the latest turn (provider.h). The mic, taps and cancels go to it, so a turn
// stays with its provider even if the active one changes meanwhile.
std::atomic<provider::Provider*> s_prov{nullptr};

provider::Provider& prov() {
    provider::Provider* p = s_prov.load();
    return p ? *p : provider::active();
}

#ifndef THEPUK_NO_CLASSIC_FALLBACK
// Capture (s_cap_mu; feed() runs on the mic task).
std::mutex s_cap_mu;
bool s_listening = false;
uint32_t s_cap_turn = 0;
std::vector<int16_t> s_rec, s_pending;
uint32_t s_cap_ms = 0, s_voiced_ms = 0, s_silence_ms = 0;
float s_floor = 0;
bool s_speech = false;
size_t s_speech_at = 0;

struct Say {
    uint32_t turn;
    bool finish = false;
    std::string text, voice, lang;
    float speed = 1;
};
#endif

bool live(uint32_t turn) { return turn && s_turn.load() == turn; }

// A call's check (check_begin): its turn, 0 when none runs, and how it failed (s_check_mu).
std::atomic<uint32_t> s_check{0};
std::mutex s_check_mu;
bool s_check_failed = false, s_check_auth = false;
std::string s_check_err;

void check_failed(const std::string& why, bool auth) {
    std::lock_guard<std::mutex> lk(s_check_mu);
    if (s_check_failed) return;  // the first reason is the one
    s_check_failed = true;
    s_check_auth = auth;
    s_check_err = why;
}

void post(Event::Type type, uint32_t turn, const std::string& text = {}, uint32_t start = 0, uint32_t samples = 0,
          bool auth = false) {
    if (turn && turn == s_check.load()) {  // a call's check: nobody talks, so only a failure counts
        if (type == Event::Error) check_failed(text, auth);
        return;
    }
    if (!s_handler) return;
    Event* e = new Event{type};
    e->turn = turn;
    e->text = text;
    e->start = start;
    e->samples = samples;
    e->auth = auth;
    s_handler(e);
}

#ifndef THEPUK_NO_CLASSIC_FALLBACK
std::string auth_header() { return "Bearer " + settings::get().api_key; }

// "es_ES" / "ES-es" -> {"es", "es"}; "" or "auto" -> {"", ""}.
void split_lang(const std::string& code, std::string* lang, std::string* region) {
    std::string s;
    for (char c : code) s += c == '_' ? '-' : (char)std::tolower((unsigned char)c);
    if (s == "auto") s.clear();
    const size_t dash = s.find('-');
    *lang = s.substr(0, dash);
    *region = dash == std::string::npos ? "" : s.substr(dash + 1);
}

// Language hint for STT: a bare code, except the regional variants it knows (es-ES, pt-PT, ar-AE…).
std::string stt_lang(const std::string& code) {
    std::string l, r;
    split_lang(code, &l, &r);
    if ((l == "es" && (r == "es" || r == "mx")) || (l == "pt" && (r == "br" || r == "pt")) ||
        (l == "ar" && (r == "eg" || r == "ae" || r == "sa"))) {
        for (auto& c : r) c = (char)std::toupper((unsigned char)c);
        return l + "-" + r;
    }
    return l;
}

// Language for TTS, which wants a region for Spanish, Portuguese and Arabic ("" = auto-detect).
std::string tts_lang(const std::string& code) {
    std::string l, r;
    split_lang(code, &l, &r);
    if (l == "es") return r.empty() || r == "es" ? "es-ES" : "es-MX";  // Latin American Spanish -> es-MX
    if (l == "pt") return r == "pt" ? "pt-PT" : "pt-BR";
    if (l == "ar") return r == "ae" ? "ar-AE" : r == "sa" ? "ar-SA" : "ar-EG";
    return l;  // others are bare codes; unknown ones fall back to auto if the API rejects them
}

// ------------------------------------------------------------- capture ---

// Caller holds s_cap_mu.
void end_capture_locked() {
    s_listening = false;
    s_pending.assign(s_rec.begin() + std::min(s_speech_at, s_rec.size()), s_rec.end());
    s_rec.clear();
    uint32_t turn = s_cap_turn;
    xQueueSend(s_stt_q, &turn, 0);
}

// ---------------------------------------------------------------- STT ---

void put_le(std::string& s, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) s += (char)((v >> (8 * i)) & 0xFF);
}

// 24 kHz -> 16 kHz (light low-pass, then linear interpolation) as a WAV file.
std::string to_wav(const std::vector<int16_t>& in) {
    const size_t n = in.size() * STT_RATE / RATE;
    std::string w;
    w.reserve(44 + n * 2);
    w += "RIFF";
    put_le(w, 36 + n * 2, 4);
    w += "WAVEfmt ";
    put_le(w, 16, 4);
    put_le(w, 1, 2);  // PCM
    put_le(w, 1, 2);  // mono
    put_le(w, STT_RATE, 4);
    put_le(w, STT_RATE * 2, 4);
    put_le(w, 2, 2);
    put_le(w, 16, 2);
    w += "data";
    put_le(w, n * 2, 4);
    auto at = [&](long k) -> float {
        k = std::clamp<long>(k, 0, (long)in.size() - 1);
        long a = std::max<long>(k - 1, 0), b = std::min<long>(k + 1, (long)in.size() - 1);
        return (in[a] + 2.0f * in[k] + in[b]) * 0.25f;
    };
    for (size_t i = 0; i < n; i++) {
        const double pos = (double)i * RATE / STT_RATE;
        const long k = (long)pos;
        const float f = (float)(pos - k);
        const float v = at(k) * (1 - f) + at(k + 1) * f;
        put_le(w, (uint16_t)(int16_t)std::clamp(std::lround(v), -32768L, 32767L), 2);
    }
    return w;
}

// Returns false on transport/API errors (err set); true with possibly empty text otherwise.
// *lang gets the detected language ("es-mx", "en"…), if the API reports one.
// want: the bot's language in the Grok Bot app ("" or "auto" = detect).
bool transcribe(const std::vector<int16_t>& pcm, const std::string& want, std::string* text, std::string* lang,
                std::string* err) {
    std::string boundary = "----thepuk" + util::uuid4();
    auto field = [&](const char* name, const std::string& value) {
        return "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
    };
    httpc::Request req;
    req.method = "POST";
    req.url = std::string(XAI) + "/stt";
    req.timeout_ms = 20000;
    req.headers = {{"Authorization", auth_header()},
                   {"Content-Type", "multipart/form-data; boundary=" + boundary}};
    // Option fields must precede the file. Text formatting (numbers, punctuation) needs a language.
    req.body = field("model", "grok-voice-transcribe-2.0");
    const std::string hint = want == "auto" ? "" : stt_lang(want);
    if (!hint.empty()) {
        req.body += field("format", "true");
        req.body += field("language", hint);
    }
    std::string wav = to_wav(pcm);
    req.body.reserve(req.body.size() + wav.size() + 256);
    req.body += "--" + boundary +
                "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
                "Content-Type: audio/wav\r\n\r\n";
    req.body += wav;
    std::string().swap(wav);
    req.body += "\r\n--" + boundary + "--\r\n";

    std::string body;
    const int64_t t0 = esp_timer_get_time();
    int status = httpc::fetch(req, &body, nullptr, 64 * 1024);
    ESP_LOGI(TAG, "stt %d (%u samples, %lld ms)", status, (unsigned)pcm.size(),
             (long long)((esp_timer_get_time() - t0) / 1000));
    if (status != 200) {
        ESP_LOGW(TAG, "stt failed: %.200s", body.c_str());
        *err = status == 401 || status == 403 ? "Check your xAI key" : status < 0 ? "No connection" : "Couldn't transcribe";
        return false;
    }
    cJSON* o = cJSON_Parse(body.c_str());
    const char* t = o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "text")) : nullptr;
    const char* l = o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "language")) : nullptr;
    *text = t ? t : "";
    *lang = l ? l : "";
    cJSON_Delete(o);
    while (!text->empty() && isspace((unsigned char)text->back())) text->pop_back();
    while (!text->empty() && isspace((unsigned char)text->front())) text->erase(0, 1);
    return true;
}

void stt_task(void*) {
    std::vector<int16_t> pcm;
    for (;;) {
        uint32_t turn;
        if (xQueueReceive(s_stt_q, &turn, portMAX_DELAY) != pdTRUE) continue;
        {
            std::lock_guard<std::mutex> lk(s_cap_mu);
            pcm.swap(s_pending);
            s_pending.clear();
        }
        if (!live(turn)) continue;
        std::string text, lang, err, want;
        {
            std::lock_guard<std::mutex> lk(s_mu);
            want = s_bot.voice_lang;
        }
        bool ok = transcribe(pcm, want, &text, &lang, &err);
        pcm.clear();
        bool good = ok && !text.empty();
        ESP_LOGI(TAG, "heard (%s): %s", lang.empty() ? "?" : lang.c_str(), text.c_str());
        {
            std::lock_guard<std::mutex> lk(s_mu);
            if (!live(turn)) continue;
            s_prompt = text;
            s_heard_lang = lang;
            s_stt = good ? Stt::Ready : Stt::Abort;
        }
        if (good) post(Event::UserText, turn, text);
        else post(Event::Error, turn, ok ? "Didn't catch that" : err);
    }
}

// --------------------------------------------------------------- speech ---

size_t utf8_floor(const std::string& s, size_t i) {
    while (i > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

bool sentence_end_at(const std::string& s, size_t i) {  // s[i] ends a sentence
    char c = s[i];
    return (c == '.' || c == '!' || c == '?') && (i + 1 == s.size() || s[i + 1] == ' ');
}

// Next chunk length starting at `from`.
size_t chunk_len(const std::string& s, size_t from, bool first) {
    const size_t rest = s.size() - from;
    if (first) {
        for (size_t i = from + 20; i < s.size() && i < from + FIRST_CHUNK; i++)
            if (sentence_end_at(s, i)) return i + 1 - from;
    }
    const size_t limit = first ? FIRST_CHUNK : CHUNK;
    if (rest <= limit) return rest;
    size_t best = 0;
    for (size_t i = from; i < from + limit; i++)
        if (sentence_end_at(s, i)) best = i + 1;
    if (!best)
        for (size_t i = from; i < from + limit; i++)
            if ((s[i] == ',' || s[i] == ';' || s[i] == ':') && s[i + 1] == ' ') best = i + 1;
    if (!best)
        for (size_t i = from + limit; i > from; i--)
            if (s[i] == ' ') {
                best = i;
                break;
            }
    if (!best) best = utf8_floor(s, from + limit);
    return std::max<size_t>(best - from, 1);
}

// Streams one TTS request into the speaker. Returns false if nothing could be played.
bool tts(uint32_t turn, const std::string& text, const std::string& voice, const std::string& lang, float speed) {
    cJSON* b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "text", text.c_str());
    cJSON_AddStringToObject(b, "voice_id", voice.c_str());
    cJSON_AddStringToObject(b, "language", lang.empty() ? "auto" : lang.c_str());
    cJSON* fmt = cJSON_AddObjectToObject(b, "output_format");
    cJSON_AddStringToObject(fmt, "codec", "pcm");
    cJSON_AddNumberToObject(fmt, "sample_rate", RATE);
    if (std::fabs(speed - 1.0f) > 0.01f) cJSON_AddNumberToObject(b, "speed", speed);
    cJSON_AddNumberToObject(b, "optimize_streaming_latency", 1);
    char* js = cJSON_PrintUnformatted(b);
    cJSON_Delete(b);
    httpc::Request req;
    req.method = "POST";
    req.url = std::string(XAI) + "/tts";
    req.timeout_ms = 15000;
    req.headers = {{"Authorization", auth_header()}, {"Content-Type", "application/json"}};
    req.body = js ? js : "";
    cJSON_free(js);

    httpc::Response resp;
    bool started = false, have_carry = false;
    uint8_t carry = 0;
    uint32_t start = 0, samples = 0;
    std::string errbody;
    std::vector<int16_t> pcm;
    const int64_t t0 = esp_timer_get_time();
    int status = httpc::perform(
        req, &resp,
        [&](const char* data, size_t len) {
            if (resp.status != 200) {
                if (errbody.size() < 400) errbody.append(data, std::min(len, 400 - errbody.size()));
                return true;
            }
            pcm.clear();
            size_t i = 0;
            if (have_carry && len) {
                pcm.push_back((int16_t)(carry | ((uint8_t)data[0] << 8)));
                have_carry = false;
                i = 1;
            }
            for (; i + 1 < len; i += 2) pcm.push_back((int16_t)((uint8_t)data[i] | ((uint8_t)data[i + 1] << 8)));
            if (i < len) {
                carry = (uint8_t)data[i];
                have_carry = true;
            }
            if (pcm.empty()) return live(turn);
            if (!started) {
                started = true;
                start = audio::written();
                ESP_LOGD(TAG, "tts first audio %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));
                post(Event::SayStart, turn, text, start);
            }
            const int16_t* p = pcm.data();
            size_t left = pcm.size();
            while (left) {
                if (!live(turn)) return false;
                size_t w = audio::play(p, left, 200);
                p += w;
                left -= w;
            }
            samples += pcm.size();
            return true;
        },
        [&] { return live(turn); });
    if (started) {
        post(Event::SayDone, turn, {}, start, samples);
        return true;
    }
    if (live(turn)) ESP_LOGW(TAG, "tts %d (voice %s): %s", status, voice.c_str(), errbody.c_str());
    return false;
}

void say_task(void*) {
    uint32_t spoken_turn = 0;
    bool failed = false, first = true;
    for (;;) {
        Say* raw = nullptr;
        if (xQueueReceive(s_say_q, &raw, portMAX_DELAY) != pdTRUE || !raw) continue;
        std::unique_ptr<Say> s(raw);
        if (!live(s->turn)) continue;
        if (spoken_turn != s->turn) {
            spoken_turn = s->turn;
            failed = false;
            first = true;
        }
        if (s->finish) {
            if (!failed) post(Event::Done, s->turn);
            continue;
        }
        if (failed) continue;
        for (size_t at = 0; at < s->text.size() && live(s->turn);) {
            size_t n = chunk_len(s->text, at, first);
            std::string chunk = s->text.substr(at, n);
            at += n;
            while (at < s->text.size() && s->text[at] == ' ') at++;
            bool ok = tts(s->turn, chunk, s->voice, s->lang, s->speed);
            if (!ok && live(s->turn) && !s->lang.empty()) {
                s->lang.clear();  // language code the TTS API doesn't take: let it detect
                ok = tts(s->turn, chunk, s->voice, s->lang, s->speed);
            }
            if (!ok && live(s->turn) && s->voice != "eve") {
                s->voice = "eve";  // the bot's voice may not exist in the TTS API
                ok = tts(s->turn, chunk, s->voice, s->lang, s->speed);
            }
            if (!ok) {
                if (live(s->turn)) {
                    failed = true;
                    post(Event::Error, s->turn, "Couldn't play the reply");
                }
                break;
            }
            first = false;
        }
    }
}

// ----------------------------------------------------------------- turn ---

struct Entry {
    std::string id, text;
    size_t spoken = 0;
};

struct TurnSpeech {
    uint32_t turn;
    Bot bot;
    std::vector<Entry> entries;
    bool any = false;

    void queue(const std::string& text) {
        Say* s = new Say{turn};
        s->text = text;
        s->voice = bot.voice.empty() ? "eve" : bot.voice;
        // Bot's app voice language, else whatever language the user just spoke.
        std::string lang = bot.voice_lang == "auto" ? "" : bot.voice_lang;
        if (lang.empty()) {
            std::lock_guard<std::mutex> lk(s_mu);
            lang = s_heard_lang;
        }
        s->lang = tts_lang(lang);
        s->speed = std::clamp(bot.voice_speed > 0 ? bot.voice_speed : settings::get().speed, 0.7f, 1.5f);
        if (xQueueSend(s_say_q, &s, pdMS_TO_TICKS(1000)) != pdTRUE) delete s;
        any = true;
    }

    // Speaks complete sentences as soon as they appear; the rest once the turn is over.
    void update(const std::string& id, const std::string& raw, bool final) {
        Entry* e = nullptr;
        for (auto& x : entries)
            if (x.id == id) e = &x;
        if (!e) {
            entries.push_back({id});
            e = &entries.back();
        }
        e->text = raw;
        std::string clean = speakable(raw);
        size_t from = std::min(e->spoken, clean.size());
        size_t cut = from;
        if (final) {
            cut = clean.size();
        } else {
            for (size_t i = clean.size(); i > from; i--)
                if (sentence_end_at(clean, i - 1)) {
                    cut = i;
                    break;
                }
        }
        while (from < cut && clean[from] == ' ') from++;
        if (cut > from) queue(clean.substr(from, cut - from));
        e->spoken = std::max(e->spoken, cut);
    }

    void finish() {
        for (auto& e : entries) update(e.id, e.text, true);
        Say* s = new Say{turn};
        s->finish = true;
        if (xQueueSend(s_say_q, &s, pdMS_TO_TICKS(1000)) != pdTRUE) delete s;
    }
};

std::string pretty_activity(const std::string& a) {
    if (a.empty()) return {};
    std::string s = a.rfind("is ", 0) == 0 ? a.substr(3) : a;
    if (s == "thinking") return "Thinking";
    if (s == "tool") return "Using tools";
    if (s == "computer") return "Using its computer";
    if (s == "working") return "Working";
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 'a' + 'A');
    if (s.size() > 40) s = s.substr(0, utf8_floor(s, 38)) + "…";
    return s;
}

void turn_task(void*) {
    for (;;) {
        uint32_t turn;
        if (xQueueReceive(s_turn_q, &turn, portMAX_DELAY) != pdTRUE || !live(turn)) continue;
        TurnSpeech sp{turn};
        provider::Provider* p;
        {
            std::lock_guard<std::mutex> lk(s_mu);
            sp.bot = s_bot;
            p = &prov();
        }
        provider::TextTurn cb;
        cb.prompt = [turn](std::string* text) {
            std::lock_guard<std::mutex> lk(s_mu);
            if (!live(turn) || s_stt == Stt::Abort) return provider::Prompt::Abort;
            if (s_stt == Stt::Waiting) return provider::Prompt::Pending;
            *text = s_prompt;
            return provider::Prompt::Ready;
        };
        cb.language = [] {
            std::lock_guard<std::mutex> lk(s_mu);
            return s_heard_lang;  // what STT detected for this turn
        };
        cb.on_message = [&](const std::string& id, const std::string& text) {
            if (live(turn)) sp.update(id, text, false);
        };
        cb.on_activity = [&](const std::string& a) {
            if (live(turn)) post(Event::Activity, turn, pretty_activity(a));
        };
        cb.cancelled = [turn] { return !live(turn); };
        const provider::TurnResult r = p->text_turn(sp.bot, cb);
        if (!live(turn) || r.end == provider::TurnResult::Cancelled) continue;
        if (r.end == provider::TurnResult::Ok || sp.any) sp.finish();
        else post(Event::Error, turn, r.error, 0, 0, r.auth);
    }
}

void drain_say_queue() {
    Say* s;
    while (xQueueReceive(s_say_q, &s, 0) == pdTRUE) delete s;
}

// Classic capture + STT + Grok Bot turn for `turn` (s_turn/s_bot already set).
void start_classic(uint32_t turn) {
    {
        std::lock_guard<std::mutex> lk(s_cap_mu);
        s_listening = true;
        s_cap_turn = turn;
        s_rec.clear();
        s_cap_ms = s_voiced_ms = s_silence_ms = 0;
        s_floor = 0;
        s_speech = false;
        s_speech_at = 0;
    }
    xQueueSend(s_turn_q, &turn, pdMS_TO_TICKS(100));
}
#endif  // !THEPUK_NO_CLASSIC_FALLBACK

// ----------------------------------------------------------- voice call ---

void vc_post(int type, uint32_t turn, const std::string& text, uint32_t start, uint32_t samples, bool auth) {
    post((Event::Type)type, turn, text, start, samples, auth);
}

uint32_t vc_current() { return s_turn.load(); }

uint32_t vc_adopt(const std::string& agent) {
    uint32_t turn;
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (s_turn.load()) return 0;
        turn = ++s_seq;
        if (!turn) turn = ++s_seq;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
        s_stt = Stt::Abort;
#endif
        s_rt = true;
        s_turn = turn;
        s_prov = &provider::active();  // only the active provider has a call open
    }
    post(Event::Incoming, turn, agent);
    return turn;
}

#ifndef THEPUK_NO_CLASSIC_FALLBACK
bool have_key() { return !settings::get().api_key.empty(); }
#endif

void vc_fallback(uint32_t turn) {
    if (turn && turn == s_check.load()) return check_failed("Couldn't start the voice call", false);  // the call is what's checked
#ifdef THEPUK_NO_CLASSIC_FALLBACK
    if (live(turn)) post(Event::Error, turn, "Couldn't start the voice call");
#else
    if (!prov().caps().classic_fallback || !have_key()) {  // no classic path without an xAI key
        if (live(turn)) post(Event::Error, turn, "Couldn't start the voice call");
        return;
    }
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (!live(turn) || !s_rt) return;
        s_stt = Stt::Waiting;  // s_rt stays set (the live mic keeps going to the call) until the held audio is in
    }
    ESP_LOGW(TAG, "voice call unavailable: classic turn");
    start_classic(turn);
    // What the user said while the call was being set up goes to the classic capture first (in mic-sized chunks,
    // as its VAD expects), then the live mic follows.
    const std::vector<int16_t> held = prov().take_mic();
    for (size_t at = 0; at < held.size(); at += RATE / 25)
        classic_feed(held.data() + at, std::min<size_t>(RATE / 25, held.size() - at));
    s_rt = false;
    if (!held.empty()) ESP_LOGI(TAG, "kept %u ms said while the call was set up", (unsigned)(held.size() * 1000 / RATE));
#endif
}

}  // namespace

// ------------------------------------------------------------------ API ---

void init(Handler h) {
    s_handler = h;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    if (s_turn_q) return;
    s_stt_q = xQueueCreate(4, sizeof(uint32_t));
    s_turn_q = xQueueCreate(4, sizeof(uint32_t));
    s_say_q = xQueueCreate(32, sizeof(Say*));
    s_rec.reserve(IDLE_TRIM_AT + RATE / 2);
    xTaskCreatePinnedToCoreWithCaps(turn_task, "bl_turn", 10 * 1024, nullptr, 4, nullptr, 1, STACK_CAPS);
    xTaskCreatePinnedToCoreWithCaps(stt_task, "bl_stt", 8 * 1024, nullptr, 4, nullptr, 1, STACK_CAPS);
    xTaskCreatePinnedToCoreWithCaps(say_task, "bl_say", 8 * 1024, nullptr, 4, nullptr, 1, STACK_CAPS);
#else
    if (s_inited) return;
    s_inited = true;
#endif
    const provider::Hooks hooks{vc_post, vc_current, vc_adopt, vc_fallback};
    for (provider::Provider* p : provider::all()) p->session_init(hooks);
}

uint32_t start(const Bot& bot) {
    // A call's check gives way: the call it was setting up serves this turn.
    if (const uint32_t was = s_check.exchange(0)) prov().cancel(was);
    provider::Provider& p = provider::active();
    uint32_t turn;
    const bool rt = p.usable();
    {
        std::lock_guard<std::mutex> lk(s_mu);
        turn = ++s_seq;
        if (!turn) turn = ++s_seq;
        s_bot = bot;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
        s_stt = rt ? Stt::Abort : Stt::Waiting;
        s_prompt.clear();
        s_heard_lang.clear();
#endif
        s_rt = rt;
        s_turn = turn;
        s_prov = &p;
    }
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    drain_say_queue();
#endif
    ESP_LOGD(TAG, "turn %u with %s (%s)", (unsigned)turn, bot.name.c_str(), rt ? "voice call" : "classic");
    if (rt) p.start(turn, bot);
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    else if (p.caps().classic_fallback && have_key()) start_classic(turn);
#endif
    else post(Event::Error, turn, p.linked() ? std::string("Couldn't start the voice call") : std::string("Sign in to ") + p.name());
    return turn;
}

void feed(const int16_t* pcm, size_t n) {
    if (!n) return;
    if (s_rt.load()) {
        prov().feed(pcm, n);
        return;
    }
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    classic_feed(pcm, n);
#endif
}

#ifndef THEPUK_NO_CLASSIC_FALLBACK
// On-device VAD capture for the classic path.
void classic_feed(const int16_t* pcm, size_t n) {
    bool heard = false, ended = false;
    uint32_t turn, at_ms = 0;
    float noise = 0;
    {
        std::lock_guard<std::mutex> lk(s_cap_mu);
        if (!s_listening) return;
        turn = s_cap_turn;
        const uint32_t ms = (uint32_t)(n * 1000 / RATE);
        s_cap_ms += ms;
        if (!s_speech && s_rec.size() >= IDLE_TRIM_AT) s_rec.erase(s_rec.begin(), s_rec.end() - IDLE_KEEP);
        s_rec.insert(s_rec.end(), pcm, pcm + std::min(n, MAX_SAMPLES - std::min(MAX_SAMPLES, s_rec.size())));
        if (s_cap_ms <= IGNORE_MS) return;

        double acc = 0;
        for (size_t i = 0; i < n; i++) acc += (double)pcm[i] * pcm[i];
        const float rms = (float)std::sqrt(acc / n);
        if (s_floor <= 0) s_floor = std::min(rms, MAX_FLOOR);
        const float thr = std::max(MIN_THRESHOLD, s_floor * 3);
        if (rms > thr) {
            s_voiced_ms += ms;
            s_silence_ms = 0;
            if (!s_speech && s_voiced_ms >= VOICED_MS) {
                s_speech = heard = true;
                const size_t back = (VOICED_MS + PREROLL_MS) * RATE / 1000;
                s_speech_at = s_rec.size() > back ? s_rec.size() - back : 0;
                // Talking straight after the chime seeds the noise floor with speech, so detection lags the
                // first words; the buffer isn't trimmed yet, so keep it all from the end of the chime.
                if (s_cap_ms <= EARLY_MS) s_speech_at = std::min(s_speech_at, (size_t)IGNORE_MS * RATE / 1000);
            }
        } else {
            s_floor = std::min(MAX_FLOOR, s_floor * 0.95f + rms * 0.05f);
            if (s_speech) s_silence_ms += ms;
            else s_voiced_ms = s_voiced_ms > ms ? s_voiced_ms - ms : 0;
        }
        if (s_speech && (s_silence_ms >= END_SILENCE_MS || s_rec.size() >= MAX_SAMPLES)) {
            end_capture_locked();
            ended = true;
        }
        at_ms = s_cap_ms;
        noise = s_floor;
    }
    if (heard) {
        ESP_LOGI(TAG, "speech start at %u ms (floor %.0f)", (unsigned)at_ms, noise);
        post(Event::Heard, turn);
    }
    if (ended) {
        ESP_LOGI(TAG, "speech end at %u ms (floor %.0f)", (unsigned)at_ms, noise);
        post(Event::SpeechEnd, turn);
    }
}
#endif  // !THEPUK_NO_CLASSIC_FALLBACK

void commit() {
    if (s_rt.load()) {
        prov().commit();
        return;
    }
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    std::lock_guard<std::mutex> lk(s_cap_mu);
    if (s_listening && s_speech && live(s_cap_turn)) end_capture_locked();
#endif
}

void cancel() {
    ESP_LOGD(TAG, "turn %u cancelled", (unsigned)s_turn.load());
    uint32_t was;
    {
        std::lock_guard<std::mutex> lk(s_mu);
        was = s_turn.load();
        s_turn = 0;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
        s_stt = Stt::Abort;
#endif
    }
    prov().cancel(was);
#ifndef THEPUK_NO_CLASSIC_FALLBACK
    {
        std::lock_guard<std::mutex> lk(s_cap_mu);
        s_listening = false;
        s_rec.clear();
    }
    drain_say_queue();
#endif
}

uint32_t current() { return s_turn.load(); }

bool voice_call() { return s_rt.load(); }

bool call_open() { return prov().call_open(); }
float send_progress() { return s_rt.load() ? prov().send_progress() : -1; }
bool call_ready() { return prov().call_ready(); }

uint32_t check_begin(const Bot& bot, std::string* err) {
    std::string why;
    if (!err) err = &why;
    provider::Provider& p = provider::active();
    if (!p.usable()) {
        *err = p.linked() ? std::string("Couldn't start the voice call") : std::string("Sign in to ") + p.name();
        return 0;
    }
    uint32_t turn;
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (s_turn.load() || s_check.load()) {
            *err = "A conversation is on";
            return 0;
        }
        turn = ++s_seq;
        if (!turn) turn = ++s_seq;
        s_bot = bot;
#ifndef THEPUK_NO_CLASSIC_FALLBACK
        s_stt = Stt::Abort;
#endif
        s_rt = true;
        s_prov = &p;
        {
            std::lock_guard<std::mutex> ck(s_check_mu);
            s_check_failed = s_check_auth = false;
            s_check_err.clear();
        }
        s_check = turn;
        s_turn = turn;
    }
    ESP_LOGI(TAG, "call check %u with %s", (unsigned)turn, bot.name.c_str());
    p.start(turn, bot);
    return turn;
}

Check check_state(uint32_t id, std::string* err, bool* auth) {
    if (!id || s_check.load() != id) return Check::Gone;
    {
        std::lock_guard<std::mutex> lk(s_check_mu);
        if (s_check_failed) {
            if (err) *err = s_check_err;
            if (auth) *auth = s_check_auth;
            return Check::Failed;
        }
    }
    if (!live(id)) return Check::Gone;
    return prov().call_ready() ? Check::Ready : Check::Pending;
}

void check_end(uint32_t id) {
    uint32_t want = id;
    if (!id || !s_check.compare_exchange_strong(want, 0)) return;  // a turn took the call over, or it was hung up
    if (!live(id)) return;
    cancel();
    hang_up();
    audio::flush();  // an assistant that greets as its call comes up may have queued its first words
}

void hang_up() {
    // A call's check ends with its call (check_state(): Gone).
    if (const uint32_t was = s_check.exchange(0)) {
        bool mine;
        {
            std::lock_guard<std::mutex> lk(s_mu);
            mine = s_turn.load() == was;
            if (mine) s_turn = 0;
        }
        if (mine) prov().cancel(was);
    }
    prov().hang_up();
    s_prov = nullptr;  // the next turn goes to the active provider (it may have changed)
}
std::vector<std::string> news() { return prov().news(); }
bool work_pending() { return prov().work_pending(); }
void set_viewing(const std::string& agent_id) { prov().set_viewing(agent_id); }

// ----------------------------------------------------------- speakable ---

std::string speakable(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool in_fence = false;
    size_t pos = 0;
    auto flush_line = [&](std::string line) {
        // Trim and drop block markers.
        size_t a = 0;
        while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) a++;
        line = line.substr(a);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\t')) line.pop_back();
        if (line.rfind("```", 0) == 0) {
            in_fence = !in_fence;
            return;
        }
        if (in_fence || line.empty()) return;
        while (!line.empty() && (line[0] == '#' || line[0] == '>')) line.erase(0, 1);
        if (line.size() > 1 && (line[0] == '-' || line[0] == '*' || line[0] == '+') && line[1] == ' ') line.erase(0, 2);
        size_t d = 0;
        while (d < line.size() && isdigit((unsigned char)line[d])) d++;
        if (d && d + 1 < line.size() && (line[d] == '.' || line[d] == ')') && line[d + 1] == ' ') line.erase(0, d + 2);
        if (line.find_first_not_of("-=*_| :") == std::string::npos) return;  // rules, table separators

        std::string s;
        for (size_t i = 0; i < line.size();) {
            unsigned char c = (unsigned char)line[i];
            // [label](url) -> label
            if (c == '[') {
                size_t close = line.find(']', i);
                if (close != std::string::npos && close + 1 < line.size() && line[close + 1] == '(') {
                    size_t end = line.find(')', close);
                    if (end != std::string::npos) {
                        s += line.substr(i + 1, close - i - 1);
                        i = end + 1;
                        continue;
                    }
                }
            }
            // bare URL -> its host
            if (line.compare(i, 7, "http://") == 0 || line.compare(i, 8, "https://") == 0) {
                size_t h = line.find("//", i) + 2;
                size_t e = h;
                while (e < line.size() && line[e] != '/' && line[e] != ' ' && line[e] != ')') e++;
                std::string host = line.substr(h, e - h);
                if (host.rfind("www.", 0) == 0) host = host.substr(4);
                s += host;
                while (e < line.size() && line[e] != ' ') e++;
                i = e;
                continue;
            }
            if (c == '*' || c == '`' || c == '~' || (c == '_' && (i + 1 < line.size() && line[i + 1] == '_'))) {
                i += (c == '_') ? 2 : 1;
                continue;
            }
            if (c == '|') {
                while (!s.empty() && s.back() == ' ') s.pop_back();
                s += ", ";
                i++;
                continue;
            }
            // Emoji and pictographs (U+2600-27BF, U+1F000+), variation selectors, ZWJ.
            if (c >= 0xF0) {
                i += 4;
                continue;
            }
            if (c == 0xE2 && i + 2 < line.size()) {
                unsigned cp = ((c & 0x0F) << 12) | (((unsigned char)line[i + 1] & 0x3F) << 6) |
                              ((unsigned char)line[i + 2] & 0x3F);
                if ((cp >= 0x2600 && cp <= 0x27BF) || cp == 0x200D || (cp >= 0x2B00 && cp <= 0x2BFF)) {
                    i += 3;
                    continue;
                }
            }
            if (c == 0xEF && i + 2 < line.size() && (unsigned char)line[i + 1] == 0xB8 &&
                (unsigned char)line[i + 2] == 0x8F) {
                i += 3;
                continue;
            }
            s += (char)c;
            i++;
        }
        // Collapse whitespace.
        std::string t;
        for (char ch : s) {
            if (ch == ' ' || ch == '\t') {
                if (!t.empty() && t.back() != ' ') t += ' ';
            } else {
                t += ch;
            }
        }
        while (!t.empty() && (t.back() == ' ' || t.back() == ',')) t.pop_back();
        while (!t.empty() && t[0] == ',') t.erase(0, 1);
        while (!t.empty() && t[0] == ' ') t.erase(0, 1);
        if (t.empty()) return;
        if (!out.empty()) {
            char last = out.back();
            if (last != '.' && last != '!' && last != '?' && last != ':' && last != ';' && last != ',') out += '.';
            out += ' ';
        }
        out += t;
    };
    while (pos <= in.size()) {
        size_t nl = in.find('\n', pos);
        if (nl == std::string::npos) nl = in.size();
        flush_line(in.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return out;
}

}  // namespace botlink
