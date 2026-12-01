#include "echo.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "resample.h"

static const char* TAG = "echo";

namespace echo {
namespace {

constexpr int RATE = 16000;          // the canceller's rate
constexpr int FILTER_LENGTH = 4;     // esp-sr's recommended length for the ESP32-S3
constexpr float REF_ACTIVE = 60.0f;  // reference RMS (of 32768) above which the speaker is playing something
constexpr float MIC_MIN = 60.0f;     // mic RMS below which there is no echo worth measuring
constexpr int HANG_FRAMES = 8;       // the room rings on for ~250 ms after the speaker stops
constexpr int LOCK_FRAMES = 15;      // ~0.5 s of echo measured...
constexpr float LOCK_DB = 15.0f;     // ...with this much of it taken out, before anything is let through
// While the speaker plays, the canceller takes the puck's own voice down ~20 dB, and what is left of it is still
// enough for the server's VAD to take for the person now and then (it transcribed "[noise]" and the bot interrupted
// itself). So while the speaker plays, the mic is passed on only while someone talks over it. That shows in how
// much the canceller takes out of the mic: the person's voice isn't echo, so it stays. Measured: 17-28 dB out of
// the bot's voice alone, 4 dB with someone talking over it at a normal level. It varies with what the bot says
// (16-34 dB from one phrase to the next), so "someone is talking" is when it takes out less than half of its usual
// (in dB, and between 6 and 12). (With "9 dB under the usual", the start of a phrase after a well-cancelled one
// passed as someone talking for 1.5 s.)
constexpr int OVER_FRAMES = 3;        // ...for this many frames (~100 ms) in a row
constexpr int OVER_HOLD = 20;         // passed on until ~650 ms after the last such frame (the gaps between words)

aec_handle_t* s_aec = nullptr;
std::mutex s_aec_mu;  // process() against pause(): the canceller goes while the mic task may be using it
bool s_paused = false;  // pause(): no canceller for now; process() passes the mic on
size_t s_frame = 0;                           // samples per canceller frame
int16_t *s_in = nullptr, *s_ref = nullptr, *s_out = nullptr;  // one frame each, aligned as the canceller wants
std::vector<int16_t> s_mic16, s_ref16;        // 16 kHz, waiting for a whole frame
resample::Down<23, 7000, 2> s_down_mic, s_down_ref;
resample::Up16to24 s_up;

std::atomic<bool> s_locked{false};
std::atomic<float> s_erle{0};  // dB taken out of the puck's voice alone, smoothed
int s_measured = 0;
int s_hang = 0;
int s_over_run = 0, s_over_hold = 0;

// One stretch of the speaker playing, for a line in the log when it ends.
struct Stretch {
    int frames = 0;           // frames with the puck's voice alone
    double mic = 0, out = 0;  // energy sums over them
    int muted = 0;            // frames not let through because it hadn't locked on yet
    int over = 0;             // frames passed on: someone was talking over it
    int64_t cpu_us = 0;
};
Stretch s_st;

float frame_rms(const int16_t* p, size_t n) {
    double acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)p[i] * p[i];
    return (float)std::sqrt(acc / n);
}

float dbfs(double energy_sum, int frames) {
    if (frames <= 0 || energy_sum <= 0) return -96.0f;
    return 20.0f * std::log10((float)std::sqrt(energy_sum / frames) / 32768.0f);
}

void one_frame(float gain, std::vector<int16_t>* out) {
    memcpy(s_in, s_mic16.data(), s_frame * sizeof(int16_t));
    memcpy(s_ref, s_ref16.data(), s_frame * sizeof(int16_t));
    s_mic16.erase(s_mic16.begin(), s_mic16.begin() + s_frame);
    s_ref16.erase(s_ref16.begin(), s_ref16.begin() + s_frame);

    const float ref = frame_rms(s_ref, s_frame), mic = frame_rms(s_in, s_frame);
    const int64_t t0 = esp_timer_get_time();
    aec_process(s_aec, s_in, s_ref, s_out);
    const int64_t cpu = esp_timer_get_time() - t0;
    const float res = frame_rms(s_out, s_frame);

    const bool far = ref > REF_ACTIVE;
    if (far) s_hang = HANG_FRAMES;
    else if (s_hang > 0) s_hang--;
    const bool playing = far || s_hang > 0;

    bool pass = !far;  // nothing playing in this frame: nothing to take out (between the bot's words too)
    if (far && mic > MIC_MIN) {
        const float db = 20.0f * std::log10(mic / std::max(res, 1.0f));
        const float cur = s_erle.load();
        const bool over = s_locked.load() && db < std::clamp(cur / 2, 6.0f, 12.0f);
        if (over) {
            // Someone talking, or the echo changed (the puck was picked up): if it stays this way, it is the echo.
            s_erle.store(cur + (db - cur) * 0.01f);
            if (++s_over_run >= OVER_FRAMES) s_over_hold = OVER_HOLD;
        } else {
            s_over_run = 0;
            s_erle.store(s_measured ? cur + (db - cur) * 0.1f : db);
            s_measured++;
            if (!s_locked.load() && s_measured >= LOCK_FRAMES && s_erle.load() >= LOCK_DB) {
                s_locked = true;
                ESP_LOGI(TAG, "locked on: %.0f dB of the puck's own voice taken out of the mic", s_erle.load());
            }
            s_st.mic += (double)mic * mic;
            s_st.out += (double)res * res;
            s_st.frames++;
            s_st.cpu_us += cpu;
        }
    }
    if (far) {
        pass = s_locked.load() && s_over_hold > 0;
        if (pass) s_st.over++;
        else if (!s_locked.load()) s_st.muted++;
    }
    if (s_over_hold > 0 && s_over_run == 0) s_over_hold--;
    if (!pass) {
        memset(s_out, 0, s_frame * sizeof(int16_t));
    } else if (gain != 1.0f) {
        for (size_t i = 0; i < s_frame; i++)
            s_out[i] = (int16_t)std::clamp(s_out[i] * gain, -32768.0f, 32767.0f);
    }
    if (!playing && (s_st.frames || s_st.over)) {
        const int ms = (int)(s_frame * 1000 / RATE);
        char over[48] = "";
        if (s_st.over) snprintf(over, sizeof over, ", someone talked over it for %d ms", s_st.over * ms);
        ESP_LOGI(TAG, "the bot spoke %d ms: mic %.0f dBFS -> %.0f dBFS (%.0f dB taken out)%s%s, %d us per %d ms frame",
                 (s_st.frames + s_st.over) * ms, dbfs(s_st.mic, s_st.frames), dbfs(s_st.out, s_st.frames),
                 dbfs(s_st.mic, s_st.frames) - dbfs(s_st.out, s_st.frames), over,
                 s_st.muted ? (s_locked.load() ? ", muted until it locked on" : ", muted: never locked on") : "",
                 s_st.frames ? (int)(s_st.cpu_us / s_st.frames) : 0, ms);
        s_st = Stretch{};
    }
    s_up.run(s_out, s_frame, out);
}

aec_config_t config() {
    aec_config_t cfg = {};
    cfg.mic_num = 1;
    cfg.ref_num = 1;
    cfg.out_num = 1;
    cfg.filter_length = FILTER_LENGTH;
    cfg.sample_rate = RATE;
    cfg.caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;  // internal RAM is left for Wi-Fi, TLS and the display
    cfg.mode = AEC_MODE_FD_LOW_COST;                 // full duplex: the person is kept while the bot talks
    cfg.nlp_level = AEC_NLP_LEVEL_AGGR;
    return cfg;
}

}  // namespace

bool init() {
    if (s_aec) return true;
    aec_config_t cfg = config();
    const size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    aec_handle_t* aec = aec_create_from_config(&cfg);
    if (!aec) {
        ESP_LOGW(TAG, "no echo canceller (out of memory?): no talk-over");
        return false;
    }
    s_frame = (size_t)aec_get_chunksize(aec);
    const size_t bytes = s_frame * sizeof(int16_t);
    s_in = (int16_t*)heap_caps_aligned_calloc(16, 1, bytes, MALLOC_CAP_SPIRAM);
    s_ref = (int16_t*)heap_caps_aligned_calloc(16, 1, bytes, MALLOC_CAP_SPIRAM);
    s_out = (int16_t*)heap_caps_aligned_calloc(16, 1, bytes, MALLOC_CAP_SPIRAM);
    if (!s_frame || !s_in || !s_ref || !s_out) {
        ESP_LOGW(TAG, "no echo canceller (frame %u): no talk-over", (unsigned)s_frame);
        return false;  // what was allocated stays: this happens once, at boot
    }
    s_mic16.reserve(s_frame * 4);
    s_ref16.reserve(s_frame * 4);
    char* what = aec_get_config_string(aec);
    ESP_LOGI(TAG, "echo canceller: %s, %u ms frames, %u KB of internal RAM", what ? what : "?",
             (unsigned)(s_frame * 1000 / RATE),
             (unsigned)((internal_before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) / 1024));
    s_aec = aec;  // last: process() uses it from the mic task once it is set
    return true;
}

void process(const int16_t* mic, const int16_t* ref, size_t n, float gain, std::vector<int16_t>* out) {
    std::lock_guard<std::mutex> lk(s_aec_mu);
    if (s_paused) {
        for (size_t i = 0; i < n; i++) out->push_back((int16_t)std::clamp(mic[i] * gain, -32768.0f, 32767.0f));
        return;
    }
    if (!s_aec) return;
    s_down_mic.run(mic, n, &s_mic16);
    s_down_ref.run(ref, n, &s_ref16);
    while (s_mic16.size() >= s_frame && s_ref16.size() >= s_frame) one_frame(gain, out);
}

void reset() {
    if (s_locked.exchange(false)) ESP_LOGI(TAG, "the echo changed: locking on again");
    s_measured = 0;
    s_erle = 0;
    s_over_run = s_over_hold = 0;
}

void pause() {
    std::lock_guard<std::mutex> lk(s_aec_mu);
    if (!s_aec || s_paused) return;
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    aec_destroy(s_aec);
    s_aec = nullptr;
    s_paused = true;
    s_mic16.clear();
    s_ref16.clear();
    ESP_LOGI(TAG, "echo canceller paused: %u KB of internal RAM lent",
             (unsigned)((heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - before) / 1024));
}

void resume() {
    {
        std::lock_guard<std::mutex> lk(s_aec_mu);
        if (!s_paused) return;
    }
    aec_config_t cfg = config();
    aec_handle_t* aec = aec_create_from_config(&cfg);
    if (!aec) {
        ESP_LOGW(TAG, "echo canceller still paused: no memory for it");
        return;
    }
    std::lock_guard<std::mutex> lk(s_aec_mu);
    s_aec = aec;
    s_paused = false;
    reset();
    ESP_LOGI(TAG, "echo canceller back");
}

bool paused() {
    std::lock_guard<std::mutex> lk(s_aec_mu);
    return s_paused;
}

bool locked() { return s_locked.load(); }
float taken_out_db() { return s_erle.load(); }

}  // namespace echo
