#include "audio.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "board.h"
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
#include "respeaker_speech.h"
#endif
#include "echo.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ext.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "audio";

namespace {

// The speaker's ring: 10 s of assistant audio, in PSRAM for as long as the firmware runs. A reply that runs further
// ahead of the speaker is held by its call engine in blocks taken as they are needed, a quarter the size
// (voicecall.cpp, play_hold): each second less here is four more of a long reply there. At 45 s the ring was 2.1 MB
// of PSRAM's 5 MB, whether anything played or not: a puck showing ten bots' pictures had half a megabyte left at
// idle, no room for a call once a few pages had been looked at, and none to hold a long reply (2026-12-03).
constexpr size_t RING_SAMPLES = audio::RATE * 10;
constexpr size_t SPK_CHUNK = 480;                  // 20 ms
constexpr size_t MIC_CHUNK = 960;                  // 40 ms
constexpr int PREBUFFER_CHUNKS = 5;                // wait up to 100 ms to fill before starting
constexpr int64_t IDLE_PAUSE_US = 20000000LL;      // auto-pause codecs after 20 s of silence while awake

int16_t* s_ring = nullptr;
std::atomic<uint32_t> s_head{0};  // written
std::atomic<uint32_t> s_tail{0};  // played
std::atomic<bool> s_flush{false};
std::atomic<bool> s_active{false};
std::atomic<bool> s_capture{false};
std::atomic<int64_t> s_hold_until_us{0};
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
std::atomic<bool> s_reset_speech{false};
std::atomic<bool> s_reduce_playback{false};
std::atomic<float> s_pending_rms{0};
std::mutex s_reference_mu;
EXT_RAM_BSS_ATTR RespeakerSpeech::Reference s_reference;
static_assert(SPK_CHUNK == RespeakerSpeech::speaker_samples);
#endif
std::atomic<float> s_mic_level{0};
// The mic hears the puck's own chime: until then it's treated as silence (no wave on screen, nothing sent).
std::atomic<int64_t> s_mic_mute_until_us{0};
std::atomic<float> s_out_level{0};
// pause(): both tasks park on a notification until resume().
std::mutex s_power_mu;
std::atomic<bool> s_paused{false};
std::atomic<int> s_parked{0};
std::atomic<int64_t> s_last_activity_us{0};
TaskHandle_t s_spk_task = nullptr, s_mic_task = nullptr;

// At the top of each audio task's loop: parks it while paused. True if it parked (the caller starts over).
bool park_if_paused() {
    if (!s_paused.load()) return false;
    s_parked++;
    while (s_paused.load()) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    s_parked--;
    return true;
}

void wake_audio_tasks() {
    if (s_spk_task) xTaskNotifyGive(s_spk_task);
    if (s_mic_task) xTaskNotifyGive(s_mic_task);
}

audio::MicSink s_sink = nullptr;
void* s_sink_ctx = nullptr;
int s_volume = 70;

float frame_rms(const int16_t* pcm, size_t n) {
    if (!n) return 0;
    double acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)pcm[i] * pcm[i];
    return std::sqrt(acc / n);
}

float level_from_rms(float amplitude) {
    const float rms = amplitude / 32768.0f;
    if (rms < 1e-5) return 0;
    float db = 20.0f * std::log10((float)rms);  // ~ -60 .. 0
    float l = (db + 52.0f) / 42.0f;
    return l < 0 ? 0 : (l > 1 ? 1 : l);
}

void smooth(std::atomic<float>& dst, float v) {
    float cur = dst.load();
    float k = v > cur ? 0.6f : 0.25f;  // fast attack, slower release
    dst.store(cur + (v - cur) * k);
}

void speaker_task(void*) {
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
    RespeakerSpeech::Playback playback;
#endif
    static int16_t buf[SPK_CHUNK];
    int waited = 0;
    bool started = false;
    while (true) {
        if (park_if_paused()) continue;
        if (s_flush.exchange(false)) {
            s_hold_until_us = 0;
            s_tail.store(s_head.load());
            started = false;
        }
        uint32_t head = s_head.load(std::memory_order_acquire);
        uint32_t tail = s_tail.load();
        size_t avail = head - tail;
        size_t n = 0;
        if (audio::playback_held()) {
            // Keep the duplex clock and echo reference running with silence.
            // Leave the tail and prebuffer alone, just as they were before the hold.
        } else if (avail > 0) {
            if (!started && avail < SPK_CHUNK * PREBUFFER_CHUNKS && waited < PREBUFFER_CHUNKS) {
                waited++;
            } else {
                started = true;
                waited = 0;
                n = avail < SPK_CHUNK ? avail : SPK_CHUNK;
                for (size_t i = 0; i < n; i++) buf[i] = s_ring[(tail + i) % RING_SAMPLES];
                s_tail.store(tail + n, std::memory_order_release);
            }
        } else {
            if (started) ext::on_speaker_underrun();
            started = false;
            waited = 0;
        }
        if (n < SPK_CHUNK) memset(buf + n, 0, (SPK_CHUNK - n) * sizeof(int16_t));
        s_active.store(n > 0 || (s_head.load() != s_tail.load()));
        smooth(s_out_level, level_from_rms(frame_rms(buf, n)));
        ext::on_speaker_frame(buf, SPK_CHUNK, n > 0);
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
        playback.apply(buf, s_reduce_playback.load() && s_capture.load() && audio::duplex());
        {
            std::lock_guard<std::mutex> lock(s_reference_mu);
            s_reference.append(buf, n > 0);
        }
#endif
        if (board::speaker()) esp_codec_dev_write(board::speaker(), buf, sizeof(buf));
        else vTaskDelay(pdMS_TO_TICKS(20));
    }
}

std::atomic<bool> s_talk_setting{true};  // the "talk over the bot" setting

// Talk-over on the puck: the echo canceller (echo.h) on the mic and the speaker reference the ES7210 records with it.
//
// The echo has to fit the converter first. At the default +30 dB mic gain the puck's own voice came in at about
// twice the level sent to the speaker and clipped at full scale, and a clipped echo can't be subtracted. So with
// talk-over on the mic's analog gain is DUCK_DB lower than the setting, and what comes out of the canceller is
// scaled back up, so everything after it gets the level the setting asks for. If the echo still clips (a higher
// volume), the gain goes down another step and stays there.
constexpr int DUCK_DB = 12;
constexpr int DUCK_STEP_DB = 6;
constexpr int REF_GAIN_DB = 18;  // the reference is weak at 0 dB (5% of full scale for a full-scale reply)
constexpr int CLIP = 32000;
constexpr int CLIPS = 3;         // chunks that clipped before the gain goes down

std::atomic<bool> s_echo_ok{false};     // the canceller was set up
std::atomic<int> s_gain_db{30};         // the mic gain setting
std::atomic<bool> s_gain_dirty{true};   // the mic task applies it (and resets the canceller)
// Mic task only.
int s_duck_db = DUCK_DB, s_ref_gain_db = REF_GAIN_DB;
float s_makeup = 1.0f;
int s_mic_clips = 0, s_ref_clips = 0;

bool talk_over() { return s_talk_setting.load() && s_echo_ok.load() && !echo::paused(); }

void apply_mic_gain() {
    const int want = s_gain_db.load();
    const int duck = talk_over() ? std::min(s_duck_db, want) : 0;  // the analog gain doesn't go below 0 dB
    board::set_mic_gain(want - duck);
    board::set_ref_gain(s_ref_gain_db);
    s_makeup = std::pow(10.0f, duck / 20.0f);
    s_mic_clips = s_ref_clips = 0;
    echo::reset();  // the echo it knew has a new level
    ESP_LOGI(TAG, "mic gain %d dB%s", want,
             duck ? (" (" + std::to_string(want - duck) + " dB at the mic for talk-over, the rest made up after it)").c_str()
                  : "");
}

// The puck's own voice has to fit the converter (see above): called while the speaker plays.
void keep_headroom(int mic_peak, int ref_peak) {
    if (mic_peak >= CLIP && ++s_mic_clips >= CLIPS && s_duck_db < s_gain_db.load()) {
        s_duck_db += DUCK_STEP_DB;
        ESP_LOGW(TAG, "the puck's own voice clips the mic: %d dB less mic gain", s_duck_db);
        apply_mic_gain();
    }
    if (ref_peak >= CLIP && ++s_ref_clips >= CLIPS && s_ref_gain_db > 0) {
        s_ref_gain_db -= DUCK_STEP_DB;
        ESP_LOGW(TAG, "the speaker reference clips: its gain is %d dB now", s_ref_gain_db);
        apply_mic_gain();
    }
}

// One chunk from the ES7210 (mic and speaker reference interleaved) into *out: the mic, with the puck's own voice
// taken out while a turn runs with talk-over on. mic and ref are MIC_CHUNK each (scratch).
void puck_mic(const int16_t* raw, int16_t* mic, int16_t* ref, bool chime, std::vector<int16_t>* out) {
    if (s_gain_dirty.exchange(false)) apply_mic_gain();
    int mic_peak = 0, ref_peak = 0;
    for (size_t i = 0; i < MIC_CHUNK; i++) {
        mic[i] = raw[2 * i];
        ref[i] = raw[2 * i + 1];
        mic_peak = std::max(mic_peak, std::abs((int)mic[i]));
        ref_peak = std::max(ref_peak, std::abs((int)ref[i]));
    }
    const bool over = talk_over();
    const bool spk_active = s_active.load();
    if (over && spk_active) keep_headroom(mic_peak, ref_peak);
    // The chime is nobody's to hear: not the server's, and not the canceller's either (both go quiet: with only
    // the mic silenced it would learn that the speaker makes no echo).
    if (chime) {
        memset(mic, 0, MIC_CHUNK * sizeof(int16_t));
        memset(ref, 0, MIC_CHUNK * sizeof(int16_t));
    }
    ext::on_mic_frame(mic, ref, MIC_CHUNK, s_makeup, spk_active);
    if (over && s_capture.load()) {
        echo::process(mic, ref, MIC_CHUNK, s_makeup, out);
        return;
    }
    // No turn (the level meter is all that listens), or no talk-over: the mic as it is, at the level the setting
    // asks for. The canceller only works while a turn runs: it would cost the battery all the time otherwise.
    out->resize(MIC_CHUNK);
    for (size_t i = 0; i < MIC_CHUNK; i++)
        (*out)[i] = (int16_t)std::clamp(mic[i] * s_makeup, -32768.0f, 32767.0f);
}

void mic_task(void*) {
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
    EXT_RAM_BSS_ATTR static RespeakerSpeech speech;
    EXT_RAM_BSS_ATTR static RespeakerSpeech::Reference reference;
    static_assert(MIC_CHUNK == RespeakerSpeech::samples);
#endif
    const int slots = board::mic_slots();
    const size_t raw_bytes = MIC_CHUNK * (size_t)slots * sizeof(int16_t);
    // In PSRAM, like this task's stack: internal RAM is short (Wi-Fi, TLS and the display need what is left).
    int16_t* raw = (int16_t*)heap_caps_malloc(raw_bytes, MALLOC_CAP_SPIRAM);
    int16_t* mic = slots == 2 ? (int16_t*)heap_caps_malloc(MIC_CHUNK * sizeof(int16_t), MALLOC_CAP_SPIRAM) : nullptr;
    int16_t* ref = slots == 2 ? (int16_t*)heap_caps_malloc(MIC_CHUNK * sizeof(int16_t), MALLOC_CAP_SPIRAM) : nullptr;
    std::vector<int16_t> out;  // what goes on from here: one chunk, or what the echo canceller had ready
    out.reserve(MIC_CHUNK * 2);
    while (true) {
        if (park_if_paused()) continue;
        if (!board::mic() || esp_codec_dev_read(board::mic(), raw, (int)raw_bytes) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
        const bool chime = esp_timer_get_time() < s_mic_mute_until_us.load();
        out.clear();
        if (slots == 2) {
            puck_mic(raw, mic, ref, chime, &out);
        } else {
            if (chime) memset(raw, 0, raw_bytes);
            ext::on_mic_frame(raw, nullptr, MIC_CHUNK, 1.0f, s_active.load());
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
            if (s_reset_speech.exchange(false)) {
                speech.reset();
                s_reduce_playback = false;
            }
            if (chime || !s_capture.load() || !audio::duplex()) {
                speech.reset();
                s_reduce_playback = false;
            } else {
                {
                    std::lock_guard<std::mutex> lock(s_reference_mu);
                    reference = s_reference;
                }
#ifdef THEPUK_TEST_CONSOLE
                const int64_t start = esp_timer_get_time();
                const int match = speech.process(raw, reference, board::mic_residual());
                if (match >= 0) ESP_LOGI(TAG, "XLmatch percent=%d us=%d", match, int(esp_timer_get_time() - start));
#else
                speech.process(raw, reference, board::mic_residual());
#endif
                // Hold the lower level across gaps in a reply to avoid pumping.
                if (speech.strong_delayed_echo()) s_reduce_playback = true;
            }
#ifdef THEPUK_LOCAL_CONTROL
            ext::on_local_audio(raw, chime ? 0 : MIC_CHUNK);
#endif
#endif
            out.assign(raw, raw + MIC_CHUNK);
        }
        if (out.empty()) continue;  // the echo canceller is still filling a frame
        // The level is of what is captured: with the microphone off (muted, or the bot's turn without talk-over) it
        // falls to nothing, so no screen shows a voice that goes nowhere.
        const bool capture = s_capture.load();
        float rms = capture ? frame_rms(out.data(), out.size()) : 0.0f;
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
        const auto* pending = capture ? speech.confirmed_frame() : nullptr;
        const float pending_rms = pending ? frame_rms(pending, MIC_CHUNK) : 0.0f;
        s_pending_rms = pending_rms;
        rms = std::max(rms, pending_rms);
#endif
        smooth(s_mic_level, level_from_rms(rms));
        if (capture && s_sink) s_sink(out.data(), out.size(), s_sink_ctx);
    }
}

}  // namespace

namespace audio {

esp_err_t start(int vol) {
    s_ring = (int16_t*)heap_caps_malloc(RING_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_ring) return ESP_ERR_NO_MEM;
    set_volume(vol);
    // Like mic_task below, speaker_task never writes flash, so its stack can live in PSRAM to leave internal/DMA RAM
    // free for Wi-Fi, TLS, and light-sleep retention.
    xTaskCreatePinnedToCoreWithCaps(speaker_task, "spk", 4096, nullptr, 9, &s_spk_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (board::mic_slots() == 2) s_echo_ok = echo::init();
    // The echo canceller runs on the mic task and needs the stack. It never writes flash, so the stack can live in
    // PSRAM (with it in internal RAM, 12 KB of that were left once Wi-Fi was up).
    xTaskCreatePinnedToCoreWithCaps(mic_task, "mic", 8192, nullptr, 8, &s_mic_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // Start in standby: play(), earcon(), and set_capture(true) power the codecs and I2S on demand.
    pause();
    ESP_LOGI(TAG, "audio started (standby until active)");
    return ESP_OK;
}

void set_volume(int v) {
    v = v < 0 ? 0 : (v > 100 ? 100 : v);
    std::lock_guard<std::mutex> lk(s_power_mu);
    s_volume = v;
    if (!s_paused.load() && board::speaker()) esp_codec_dev_set_out_vol(board::speaker(), s_volume);
}

int volume() { return s_volume; }

void set_mic_sink(MicSink sink, void* ctx) {
    s_sink_ctx = ctx;
    s_sink = sink;
}

void set_capture(bool on) {
    if (on) resume();
    s_capture.store(on);
    if (!on) s_hold_until_us = 0;
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
    if (!on) {
        s_pending_rms = 0;
        s_reset_speech = true;  // even a mute shorter than one mic read drops the pending voice
    }
#endif
    s_last_activity_us.store(esp_timer_get_time());
}

bool capturing() { return s_capture.load(); }

bool duplex() {
    if (board::mic_slots() == 2) return talk_over();
    return s_talk_setting.load() && board::duplex();
}

void set_mic_gain(int db) {
    if (board::mic_slots() == 2) {
        s_gain_db = db;
        s_gain_dirty = true;
    } else {
        board::set_mic_gain(db);
    }
}

void set_talk_over(bool on) {
    if (s_talk_setting.exchange(on) == on) return;
    if (!on) s_hold_until_us = 0;
    if (board::mic_slots() == 2) s_gain_dirty = true;  // the mic gain follows (lower with talk-over on: see DUCK_DB)
}
float mic_level() { return s_mic_level.load(); }
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
float pending_mic_rms() { return s_pending_rms.load(); }
#endif

size_t play(const int16_t* pcm, size_t samples, int timeout_ms) {
    if (!s_ring || !samples) return 0;
    if (s_paused.load()) resume();
    s_last_activity_us.store(esp_timer_get_time());
    size_t done = 0;
    int waited = 0;
    while (done < samples) {
        uint32_t head = s_head.load();
        size_t free_space = RING_SAMPLES - (head - s_tail.load(std::memory_order_acquire)) - 1;
        if (free_space == 0) {
            if (waited >= timeout_ms) break;
            vTaskDelay(pdMS_TO_TICKS(10));
            waited += 10;
            continue;
        }
        size_t n = samples - done < free_space ? samples - done : free_space;
        for (size_t i = 0; i < n; i++) s_ring[(head + i) % RING_SAMPLES] = pcm[done + i];
        s_head.store(head + n, std::memory_order_release);
        done += n;
    }
    s_active.store(true);
    return done;
}

void hold_playback(int ms) {
    s_hold_until_us = ms > 0 ? esp_timer_get_time() + int64_t(ms) * 1000 : 0;
}

bool playback_held() {
    const int64_t until = s_hold_until_us.load();
    return until && capturing() && duplex() && esp_timer_get_time() < until;
}

void flush() {
    if (s_paused.load()) {
        s_hold_until_us = 0;
        s_tail.store(s_head.load());
        s_active.store(false);
        return;
    }
    s_flush.store(true);
    // Wait for the speaker task to acknowledge so callers see a consistent state.
    for (int i = 0; i < 10 && s_flush.load(); i++) vTaskDelay(pdMS_TO_TICKS(5));
}

bool playing() { return s_active.load() || s_head.load() != s_tail.load(); }

bool pause() {
    std::lock_guard<std::mutex> lk(s_power_mu);
    if (s_paused.load()) return true;
    s_paused = true;
    for (int i = 0; i < 100 && s_parked.load() < 2; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (s_parked.load() < 2) {
        ESP_LOGW(TAG, "audio didn't pause (%d of 2 tasks)", s_parked.load());
        s_paused = false;
        wake_audio_tasks();
        return false;
    }
    board::audio_power(false);
    s_mic_level = 0;
    s_out_level = 0;
    return true;
}

void resume() {
    std::lock_guard<std::mutex> lk(s_power_mu);
    s_last_activity_us.store(esp_timer_get_time());
    if (!s_paused.load()) return;
    board::audio_power(true);
    if (board::mic_slots() == 2) s_gain_dirty = true;  // the mic and reference gains (and a fresh echo canceller)
    if (board::speaker()) esp_codec_dev_set_out_vol(board::speaker(), s_volume);
    s_paused = false;
    wake_audio_tasks();
}

bool paused() { return s_paused.load(); }

void idle_tick() {
    if (s_paused.load()) return;
    const int64_t now = esp_timer_get_time();
    if (s_capture.load() || s_active.load() || s_head.load() != s_tail.load()) {
        s_last_activity_us.store(now);
        return;
    }
    if (now - s_last_activity_us.load() >= IDLE_PAUSE_US) pause();
}

uint32_t written() { return s_head.load(); }
uint32_t played() { return s_tail.load(); }
float out_level() { return s_out_level.load(); }

std::atomic<uint32_t> s_earcons{0};

void earcon(Earcon e) {
    static const Note start[] = {{660, 990, 120, 0, Env::Lin}}, end[] = {{880, 587, 120, 0, Env::Lin}},
                      error[] = {{330, 330, 110, 40, Env::Lin}, {220, 220, 150, 0, Env::Lin}},
                      tick[] = {{1600, 1600, 18, 0, Env::Click}},
                      plug[] = {{0, 0, 30, 20, Env::Crackle}, {988, 988, 90, 10, Env::Bell}, {1480, 1480, 200, 0, Env::Bell}},
                      unplug[] = {{1480, 1480, 90, 10, Env::Bell}, {988, 988, 180, 0, Env::Bell}},
                      full[] = {{988, 988, 80, 10, Env::Bell}, {1480, 1480, 80, 10, Env::Bell}, {1976, 1976, 220, 0, Env::Bell}};
    struct Tune {
        const Note* notes;
        int n;
    };
    const Tune tunes[] = {{start, 1}, {end, 1}, {error, 2}, {tick, 1}, {plug, 3}, {unplug, 2}, {full, 3}};
    tune(tunes[(int)e].notes, tunes[(int)e].n);
}

void tune(const Note* notes, int n, float gain) {
    if (s_paused.load()) resume();
    constexpr size_t MAX = RATE * 45 / 100;  // 450 ms, the longest (Full's)
    EXT_RAM_BSS_ATTR static int16_t tone[MAX];  // in PSRAM where the build allows it (internal RAM is scarce)
    size_t len = 0;
    uint32_t noise = 12345;
    for (int k = 0; k < n; k++) {
        const Note& nt = notes[k];
        const size_t N = std::min((size_t)(RATE * nt.ms / 1000), MAX - len);
        float phase = 0;
        for (size_t i = 0; i < N; i++) {
            const float t = (float)i / N;
            if (nt.env == Env::Crackle) {
                noise = noise * 1103515245u + 12345u;
                const float v = (float)(int16_t)(noise >> 16) / 32768.0f;
                tone[len++] = (int16_t)(v * std::exp(-6.0f * t) * 6000.0f * gain);
                continue;
            }
            const float f = nt.f0 + (nt.f1 - nt.f0) * t;
            phase += 2.0f * (float)M_PI * f / RATE;
            const float env = nt.env == Env::Click  ? std::exp(-5.0f * t)
                              : nt.env == Env::Bell ? (t < 0.04f ? t / 0.04f : std::exp(-4.2f * (t - 0.04f)))
                              : nt.env == Env::Soft ? std::sin((float)M_PI * t)
                              : t < 0.1f        ? t / 0.1f
                                                : (1.0f - t) / 0.9f;
            tone[len++] = (int16_t)(std::sin(phase) * env * 5000.0f * gain);
        }
        for (size_t i = 0; i < (size_t)(RATE * nt.gap / 1000) && len < MAX; i++) tone[len++] = 0;
    }
    // The tone, ~60 ms in the I2S DMA queue, and some room echo.
    s_mic_mute_until_us.store(esp_timer_get_time() + (int64_t)(len * 1000 / RATE + 130) * 1000);
    play(tone, len, 50);
    s_earcons++;
}

uint32_t earcons() { return s_earcons.load(); }

}  // namespace audio
