#include "board.h"

// The Seeed reSpeaker XVF3800 with a XIAO ESP32S3 (Kconfig.board): the XMOS XVF3800 takes the four mics, cancels the
// echo and sends processed speech and the echo-cancelled first mic to the ESP. The XVF3800 uses playback from
// the ESP as the echo reference and passes it to the AIC3104 codec. No screen, no touch, no battery, one button.
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>
#include "audio.h"
#include "audio_codec_data_if.h"
#include "audio_codec_if.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "resample.h"
#include "ring.h"

static const char* TAG = "board";

namespace {

// Pins: the XIAO's, as the reSpeaker wires them.
constexpr gpio_num_t PIN_I2C_SDA = GPIO_NUM_5;
constexpr gpio_num_t PIN_I2C_SCL = GPIO_NUM_6;
constexpr gpio_num_t PIN_I2S_WS = GPIO_NUM_7;
constexpr gpio_num_t PIN_I2S_BCLK = GPIO_NUM_8;
constexpr gpio_num_t PIN_I2S_DIN = GPIO_NUM_43;   // XVF3800 to ESP: the processed mic (UART0's TX by default)
constexpr gpio_num_t PIN_I2S_DOUT = GPIO_NUM_44;  // ESP to XVF3800: the speaker (UART0's RX by default)

constexpr uint8_t XVF_ADDR = 0x2C;
constexpr uint8_t AIC_ADDR = 0x18;

// The puk's audio is 24 kHz mono; Seeed's I2S firmware for the XVF3800 runs at 16 kHz, 32-bit stereo, with the ESP
// driving the clocks. Calls use the processed left channel. The acoustic check uses the right channel.
constexpr int AUDIO_RATE = 24000;
constexpr int I2S_RATE = 16000;
constexpr int I2S_FRAMES = I2S_RATE / 100;  // 10 ms

// The XVF3800's control over I2C: write {resource, command (| 0x80 to read), length (+1 to read)}, then read back
// {status, the bytes}; status 0 is done.
constexpr uint8_t RES_GPO = 20, CMD_GPO_READ = 0, CMD_GPO_WRITE = 1;  // outputs, in order X0D11, X0D30, X0D31, X0D33, X0D39
constexpr uint8_t CMD_LED_EFFECT = 12, CMD_LED_BRIGHTNESS = 13, CMD_LED_RING_PRE_108 = 18, CMD_LED_RING = 19;
constexpr uint8_t GPO_MUTE = 30;     // X0D30: the mics muted, and the red LED
constexpr uint8_t GPO_LED_PWR = 33;  // X0D33: WS2812 ring power (1 = on)
constexpr uint8_t RES_PP = 17, CMD_PP_AGCMAXGAIN = 11, CMD_PP_ECHOONOFF = 23, CMD_PP_NLATTENONOFF = 27,
                  CMD_PP_DTSENSITIVE = 31;
constexpr uint8_t RES_AEC = 33, CMD_AEC_CONVERGED = 3, CMD_AEC_ASROUTONOFF = 35, CMD_SHF_BYPASS = 70;
constexpr uint8_t RES_AUDIO_MGR = 35, CMD_AUDIO_MGR_MIC_GAIN = 0, CMD_AUDIO_MGR_OP_L = 15,
                  CMD_AUDIO_MGR_OP_R = 19, CMD_AUDIO_MGR_SYS_DELAY = 26;
constexpr uint8_t RES_IO_CONFIG = 36, CMD_GPI_READ = 0;  // individual inputs X1D09, X1D13, X1D34
constexpr uint8_t CMD_MUTE_FUNCTION_ENABLE = 8;         // fw >= 1.0.9: 0 lets the host own mute
constexpr uint8_t RES_DFU = 240, CMD_DFU_VERSION = 88;

i2c_master_bus_handle_t s_i2c = nullptr;
i2c_master_dev_handle_t s_xvf = nullptr;
i2c_master_dev_handle_t s_aic = nullptr;
std::mutex s_i2c_mu;
uint32_t s_xvf_ver = 0;
i2s_chan_handle_t s_tx = nullptr;
i2s_chan_handle_t s_rx = nullptr;
esp_codec_dev_handle_t s_spk = nullptr;
esp_codec_dev_handle_t s_mic = nullptr;
std::atomic<bool> s_button{false};
std::atomic<bool> s_mute{false};  // what the app asked of X0D30 (board::set_mic_mute)
bool s_audio_on = false;
int s_brightness = 50;
bool s_ring_ready = false;
uint32_t s_last_leds[board::LED_COUNT] = {};
bool s_leds_valid = false;
lv_display_t* s_disp = nullptr;
TaskHandle_t s_lv_task = nullptr;

int xvf_read(uint8_t res, uint8_t cmd, uint8_t* out, int n) {
    if (!s_xvf) return -1;
    const uint8_t req[3] = {res, (uint8_t)(cmd | 0x80), (uint8_t)(n + 1)};
    uint8_t resp[8];
    if (n + 1 > (int)sizeof(resp)) return -1;
    for (int attempt = 0; attempt < 10; attempt++) {
        {
            std::lock_guard<std::mutex> lk(s_i2c_mu);
            if (i2c_master_transmit_receive(s_xvf, req, 3, resp, n + 1, 50) != ESP_OK) return -1;
        }
        if (resp[0] == 0) {
            memcpy(out, resp + 1, n);
            return 0;
        }
        if (resp[0] != 1 && resp[0] != 0x40) return resp[0];  // CTRL_WAIT / SERVICER_COMMAND_RETRY
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return resp[0];
}

bool xvf_write(uint8_t res, uint8_t cmd, const uint8_t* data, int n) {
    if (!s_xvf) return false;
    uint8_t req[3 + 64] = {res, cmd, (uint8_t)n};
    if (3 + n > (int)sizeof(req)) return false;
    if (n > 0 && data) memcpy(req + 3, data, n);
    std::lock_guard<std::mutex> lk(s_i2c_mu);
    return i2c_master_transmit(s_xvf, req, 3 + n, 50) == ESP_OK;
}

bool xvf_set_mute(bool on) {
    const uint8_t v[2] = {GPO_MUTE, (uint8_t)(on ? 1 : 0)};
    return xvf_write(RES_GPO, CMD_GPO_WRITE, v, 2);
}

// The button, read over I2C every 20 ms (a press is 100 ms at the shortest). Every 40 ms GPO_MUTE is put back to what
// the app asked, either way: an XVF3800 firmware before 1.0.9 flips it at each press of the button, and a later one
// keeps it through the ESP's restarts. So the chip never mutes or unmutes the mics behind the app's back, nor cuts the
// LED ring's power.
void button_task(void*) {
    bool prev = false;
    for (int tick = 0;; tick++) {
        // With the chip's mute function off, firmware 1.0.9 can return a zero
        // packed mask (command 6) even while the button input X1D09 is high.
        uint8_t v[3];
        if (xvf_read(RES_IO_CONFIG, CMD_GPI_READ, v, sizeof(v)) == 0 && v[0] <= 1) {
            const bool down = v[0] == 0;
            if (down != prev) {
                prev = down;
                ESP_LOGI(TAG, "button %s (gpi=%02x)", down ? "down" : "up", v[0]);
            }
            s_button = down;
        }
        if (tick % 2 == 0) {
            uint8_t g[5];
            if (xvf_read(RES_GPO, CMD_GPO_READ, g, 5) == 0) {
                const bool want = s_mute.load();
                if ((g[1] & 1) != want) {
                    ESP_LOGW(TAG, "XVF3800 mute %s, not as asked (gpo=%02x,%02x,%02x,%02x,%02x); setting it %s",
                             g[1] & 1 ? "on" : "off", g[0], g[1], g[2], g[3], g[4], want ? "on" : "off");
                    xvf_set_mute(want);
                }
                if ((g[3] & 1) == 0 && s_ring_ready) {
                    ESP_LOGW(TAG, "XVF3800 LED power dropped (gpo=%02x,%02x,%02x,%02x,%02x); restoring", g[0], g[1], g[2], g[3], g[4]);
                    s_ring_ready = false;
                    s_leds_valid = false;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

esp_err_t init_i2c() {
    i2c_master_bus_config_t cfg = {};
    cfg.i2c_port = I2C_NUM_0;
    cfg.sda_io_num = PIN_I2C_SDA;
    cfg.scl_io_num = PIN_I2C_SCL;
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = true;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&cfg, &s_i2c), TAG, "i2c bus");
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.scl_speed_hz = 100000;
    dev.device_address = XVF_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &dev, &s_xvf), TAG, "xvf3800");
    dev.device_address = AIC_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &dev, &s_aic), TAG, "aic3104");
    return ESP_OK;
}

// ---- Audio: an esp_codec_dev data interface that converts between the puk's 24 kHz mono and the XVF3800's I2S ----

resample::Down<23, 7000, 2> s_down;  // the speaker, 24 to 16 kHz
resample::Up16to24 s_up;             // the mic, 16 to 24 kHz
std::vector<int16_t> s_spk16, s_mic24;
size_t s_mic24_pos = 0;
int32_t s_i2s_buf[2 * I2S_FRAMES];  // one 10 ms frame, both channels (each direction is one task's)
int32_t s_i2s_out[2 * I2S_FRAMES];
std::atomic<board::AcousticProbe> s_probe{nullptr};
// Category 3 measures the chime locally, before cancellation.
// Category 7 with ASROUTONOFF=0 measures mic 0 after cancellation, before suppression.
// With ASROUTONOFF=1, (7,3) is the speech-recognition beam.
enum class Right { Unavailable, Residual, Asr };
std::atomic<Right> s_right{Right::Unavailable};
std::mutex s_route_mu;
bool s_want_asr = false;
int16_t s_right16[4 * I2S_FRAMES];
size_t s_right_count = 0;
std::atomic<int64_t> s_right_ready_us{0};
bool route_right(uint8_t category, uint8_t index = 0) {
    const uint8_t route[2] = {category, index};
    uint8_t actual[2] = {};
    return xvf_write(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_R, route, 2) &&
           xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_R, actual, 2) == 0 &&
           memcmp(route, actual, 2) == 0;
}

void select_beam() {
    s_right = Right::Unavailable;
    const int32_t mode = s_want_asr ? 1 : 0;
    int32_t actual = -1;
    const bool ok = xvf_write(RES_AEC, CMD_AEC_ASROUTONOFF, (const uint8_t*)&mode, sizeof(mode)) &&
                    xvf_read(RES_AEC, CMD_AEC_ASROUTONOFF, (uint8_t*)&actual, sizeof(actual)) == 0 &&
                    actual == mode && route_right(7, s_want_asr ? 3 : 0);
    // Drain queued I2S data from the previous route.
    s_right_ready_us = esp_timer_get_time() + 200000;
    if (ok) s_right = s_want_asr ? Right::Asr : Right::Residual;
    else ESP_LOGW(TAG, "XVF3800 right channel unavailable (ASR=%ld)", (long)mode);
}

// Leave headroom for the local speaker at the input of the echo canceller. The output
// AGC still sets the level of the caller's voice. Never raise a lower hardware setting.
void set_input_headroom() {
    constexpr float limit = 16.0f;
    float gain = 0, actual = 0;
    if (xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_MIC_GAIN, (uint8_t*)&gain, sizeof(gain)) != 0) {
        ESP_LOGW(TAG, "XVF3800 mic gain unavailable");
        return;
    }
    if (gain > limit) {
        if (!xvf_write(RES_AUDIO_MGR, CMD_AUDIO_MGR_MIC_GAIN, (const uint8_t*)&limit, sizeof(limit)) ||
            xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_MIC_GAIN, (uint8_t*)&actual, sizeof(actual)) != 0 || actual != limit) {
            ESP_LOGW(TAG, "XVF3800 mic gain change failed");
            return;
        }
    } else actual = gain;
    ESP_LOGI(TAG, "XVF3800 mic gain %.1f -> %.1f", gain, actual);
}

#ifdef THEPUK_TEST_CONSOLE
std::atomic<int> s_play_peak{0};
#endif

void probe_mic(size_t frames) {
    // Match the normal mic task's 40 ms analysis window even though I2S reads 10 ms at a time.
    static int16_t pcm[I2S_RATE * 40 / 1000];
    static size_t count = 0;
    const auto probe = s_probe.load();
    if (!probe || s_mute.load()) {
        count = 0;
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        pcm[count++] = (int16_t)(s_i2s_buf[2 * i + 1] >> 16);
        if (count == sizeof(pcm) / sizeof(pcm[0])) {
            probe(pcm, count, I2S_RATE);
            count = 0;
        }
    }
}

int data_open(const audio_codec_data_if_t*, void*, int) { return ESP_CODEC_DEV_OK; }
bool data_is_open(const audio_codec_data_if_t*) { return true; }
int data_enable(const audio_codec_data_if_t*, esp_codec_dev_type_t, bool) { return ESP_CODEC_DEV_OK; }
int data_close(const audio_codec_data_if_t*) { return ESP_CODEC_DEV_OK; }

int data_set_fmt(const audio_codec_data_if_t*, esp_codec_dev_type_t, esp_codec_dev_sample_info_t* fs) {
    if (fs->sample_rate != AUDIO_RATE || fs->channel != 1 || fs->bits_per_sample != 16) {
        ESP_LOGE(TAG, "audio: only 24 kHz mono 16-bit, not %lu Hz x%u %u-bit", (unsigned long)fs->sample_rate,
                 fs->channel, fs->bits_per_sample);
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }
    return ESP_CODEC_DEV_OK;
}

// The mic task's read: blocks on I2S, which paces it.
int data_read(const audio_codec_data_if_t*, uint8_t* data, int size) {
    int16_t* out = (int16_t*)data;
    s_right_count = 0;
    const size_t want = size / sizeof(int16_t);
    size_t got = 0;
    while (got < want) {
        if (s_mic24_pos < s_mic24.size()) {
            const size_t n = std::min(want - got, s_mic24.size() - s_mic24_pos);
            memcpy(out + got, s_mic24.data() + s_mic24_pos, n * sizeof(int16_t));
            got += n;
            s_mic24_pos += n;
            continue;
        }
        size_t bytes = 0;
        if (i2s_channel_read(s_rx, s_i2s_buf, sizeof(s_i2s_buf), &bytes, 200) != ESP_OK || bytes == 0)
            return ESP_CODEC_DEV_READ_FAIL;
        const size_t frames = bytes / (2 * sizeof(int32_t));
#ifdef THEPUK_TEST_CONSOLE
        // Compare the same 40 ms interval on both channels.
        static int samples = 0;
        static float before = 0, after = 0;
        if (s_right == Right::Residual && audio::capturing() && !s_mute.load()) {
            for (size_t i = 0; i < frames; ++i) {
                const float residual = s_i2s_buf[2*i+1] >> 16;
                const float clean = s_i2s_buf[2*i] >> 16;
                before += residual * residual;
                after += clean * clean;
                if (++samples == 4 * I2S_FRAMES) {
                    ESP_LOGI(TAG, "XLres rms=%d clean=%d play=%d", (int)std::sqrt(before / samples),
                             (int)std::sqrt(after / samples), s_play_peak.exchange(0));
                    samples = 0;
                    before = after = 0;
                }
            }
        } else {
            samples = 0;
            before = after = 0;
            s_play_peak = 0;
        }
#endif
        const auto right = s_right.load();
        if ((right == Right::Asr || (right == Right::Residual && audio::capturing())) &&
            !s_mute && s_right_count + frames <= 4 * I2S_FRAMES) {
            for (size_t i = 0; i < frames; ++i) s_right16[s_right_count++] = s_i2s_buf[2 * i + 1] >> 16;
        }
        probe_mic(frames);
        int16_t mono[I2S_FRAMES];
        for (size_t i = 0; i < frames; i++) mono[i] = (int16_t)(s_i2s_buf[2 * i] >> 16);  // the left channel's top bits
        s_mic24.clear();
        s_mic24_pos = 0;
        s_up.run(mono, frames, &s_mic24);
    }
    return ESP_CODEC_DEV_OK;
}


// The speaker task's write: blocks on I2S, which paces it.
int data_write(const audio_codec_data_if_t*, uint8_t* data, int size) {
    s_spk16.clear();
    s_down.run((const int16_t*)data, size / sizeof(int16_t), &s_spk16);
#ifdef THEPUK_TEST_CONSOLE
    int peak = 0;
    for (int16_t sample : s_spk16) peak = std::max(peak, std::abs((int)sample));
    if (peak > s_play_peak.load()) s_play_peak = peak;
#endif
    for (size_t at = 0; at < s_spk16.size(); at += I2S_FRAMES) {
        const size_t n = std::min<size_t>(I2S_FRAMES, s_spk16.size() - at);
        for (size_t i = 0; i < n; i++) s_i2s_out[2 * i] = s_i2s_out[2 * i + 1] = (int32_t)s_spk16[at + i] << 16;
        size_t written = 0;
        if (i2s_channel_write(s_tx, s_i2s_out, n * 2 * sizeof(int32_t), &written, 200) != ESP_OK)
            return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return ESP_CODEC_DEV_OK;
}

const audio_codec_data_if_t s_data_if = {data_open, data_is_open, data_enable, data_set_fmt, data_read, data_write,
                                         data_close};

// The volume, on the AIC3104's DAC: 0.5 dB steps from 0 dB, its mute bit below esp_codec_dev's curve (-50 dB at 0).
int aic_set_vol(const audio_codec_if_t*, float db) {
    if (!s_aic) return ESP_CODEC_DEV_WRONG_STATE;
    const uint8_t v = db <= -50.0f ? 0x80 : (uint8_t)std::clamp((int)lroundf(-db * 2), 0, 127);
    const uint8_t page0[2] = {0x00, 0x00}, left[2] = {0x2B, v}, right[2] = {0x2C, v};
    std::lock_guard<std::mutex> lk(s_i2c_mu);
    const bool ok = i2c_master_transmit(s_aic, page0, 2, 50) == ESP_OK && i2c_master_transmit(s_aic, left, 2, 50) == ESP_OK &&
                    i2c_master_transmit(s_aic, right, 2, 50) == ESP_OK;
    return ok ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

audio_codec_if_t make_aic_codec() {
    audio_codec_if_t c = {};
    c.set_vol = aic_set_vol;
    return c;
}
const audio_codec_if_t s_aic_codec = make_aic_codec();

// ---- No screen: LVGL runs the UI on a display that is never drawn ----

uint32_t lv_tick_cb() { return (uint32_t)(esp_timer_get_time() / 1000); }
void flush_cb(lv_display_t* disp, const lv_area_t*, uint8_t*) { lv_display_flush_ready(disp); }

void lvgl_task(void*) {
    while (true) {
        lv_lock();
        uint32_t wait = lv_timer_handler();
        lv_unlock();
        vTaskDelay(pdMS_TO_TICKS(std::clamp<uint32_t>(wait, 1, 30)));
    }
}

esp_err_t init_lvgl() {
    lv_init();
    lv_tick_set_cb(lv_tick_cb);
    s_disp = lv_display_create(board::LCD_W, board::LCD_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    // Only a forced refresh (lv_refr_now) draws: the display's own refresh timer is paused.
    const size_t buf_bytes = board::LCD_W * 8 * 2;
    void* buf = heap_caps_malloc(buf_bytes, MALLOC_CAP_SPIRAM);
    if (!buf) return ESP_ERR_NO_MEM;
    lv_display_set_buffers(s_disp, buf, nullptr, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_timer_pause(lv_display_get_refr_timer(s_disp));
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12 * 1024, nullptr, 4, &s_lv_task, 1);
    return ESP_OK;
}

bool init_xvf() {
    uint8_t ver[3] = {};
    if (xvf_read(RES_DFU, CMD_DFU_VERSION, ver, 3) != 0) return false;
    ESP_LOGI(TAG, "XVF3800 firmware %u.%u.%u", ver[0], ver[1], ver[2]);
    s_xvf_ver = ((uint32_t)ver[0] << 16) | ((uint32_t)ver[1] << 8) | ver[2];
    uint8_t g[5] = {}, eff = 0xFF, bri = 0xFF, mfe = 0xFF;
    const int gr = xvf_read(RES_GPO, CMD_GPO_READ, g, 5);
    const int er = xvf_read(RES_GPO, CMD_LED_EFFECT, &eff, 1);
    const int br = xvf_read(RES_GPO, CMD_LED_BRIGHTNESS, &bri, 1);
    const int mr0 = xvf_read(RES_IO_CONFIG, CMD_MUTE_FUNCTION_ENABLE, &mfe, 1);
    ESP_LOGI(TAG, "XVF3800 init: gpo(%d)=%02x,%02x,%02x,%02x,%02x eff(%d)=%u bri(%d)=%u mfe(%d)=%u",
             gr, g[0], g[1], g[2], g[3], g[4], er, eff, br, bri, mr0, mfe);
    if (s_xvf_ver >= 0x010009) {
        const uint8_t off = 0;
        const bool wok = xvf_write(RES_IO_CONFIG, CMD_MUTE_FUNCTION_ENABLE, &off, 1);
        uint8_t mfe2 = 0xFF;
        const int mr1 = xvf_read(RES_IO_CONFIG, CMD_MUTE_FUNCTION_ENABLE, &mfe2, 1);
        ESP_LOGI(TAG, "XVF3800 mute_fn=0: write=%d read(%d)=%u", wok, mr1, mfe2);
    }
    xvf_set_mute(false);  // the processor keeps its mute through the ESP's restarts
    return true;
}

void log_xvf_audio(const uint8_t* op_l, int ra, int32_t asr_on) {
    uint8_t op_r[2] = {}, shf_bp = 0xFF;
    int32_t sys_d = 0, conv = -1, echo_on = -1, nl_on = -1, dt = -1;
    float agc_max = 0;
    float early = -1, tail = -1, nonlinear = -1;
    xvf_read(RES_PP, 24, (uint8_t*)&early, sizeof(early));
    xvf_read(RES_PP, 25, (uint8_t*)&tail, sizeof(tail));
    xvf_read(RES_PP, 26, (uint8_t*)&nonlinear, sizeof(nonlinear));
    ESP_LOGI(TAG, "XVF3800 aec gamma early=%.2f tail=%.2f nonlinear=%.2f", early, tail, nonlinear);
    const int rr = xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_R, op_r, 2);
    const int rd = xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_SYS_DELAY, (uint8_t*)&sys_d, 4);
    const int rc = xvf_read(RES_AEC, CMD_AEC_CONVERGED, (uint8_t*)&conv, 4);
    const int rs = xvf_read(RES_AEC, CMD_SHF_BYPASS, &shf_bp, 1);
    const int re = xvf_read(RES_PP, CMD_PP_ECHOONOFF, (uint8_t*)&echo_on, 4);
    const int rn = xvf_read(RES_PP, CMD_PP_NLATTENONOFF, (uint8_t*)&nl_on, 4);
    const int rt = xvf_read(RES_PP, CMD_PP_DTSENSITIVE, (uint8_t*)&dt, 4);
    const int rg = xvf_read(RES_PP, CMD_PP_AGCMAXGAIN, (uint8_t*)&agc_max, 4);
    ESP_LOGI(TAG,
             "XVF3800 aec init: L=(%u,%u) R(%d)=(%u,%u) delay(%d)=%ld asr(%d)=%ld conv(%d)=%ld shf_bp(%d)=%u echo(%d)=%ld nl(%d)=%ld dt(%d)=%ld agc_max(%d)=%.1f",
             op_l[0], op_l[1], rr, op_r[0], op_r[1], rd, (long)sys_d, ra, (long)asr_on, rc, (long)conv, rs,
             shf_bp, re, (long)echo_on, rn, (long)nl_on, rt, (long)dt, rg, agc_max);
}

}  // namespace

namespace board {

// The audio processor keeps running when the ESP resets. Restore its clocks
// before the first control request, including after a long USB flash.
static esp_err_t start_clocks() {
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 6;
    chan.dma_frame_num = I2S_FRAMES;
    chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, &s_tx, &s_rx), TAG, "i2s channel");
    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(I2S_RATE);
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = PIN_I2S_BCLK;
    std_cfg.gpio_cfg.ws = PIN_I2S_WS;
    std_cfg.gpio_cfg.dout = PIN_I2S_DOUT;
    std_cfg.gpio_cfg.din = PIN_I2S_DIN;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_rx), TAG, "i2s rx on");
    return ESP_OK;
}

esp_err_t init() {
    ESP_RETURN_ON_ERROR(init_i2c(), TAG, "i2c");
    ESP_RETURN_ON_ERROR(start_clocks(), TAG, "i2s clocks");
    // Give the button and ring a chance to start before audio.
    for (int i = 0; i < 12; ++i) {
        if (init_xvf()) break;
        // A USB reset can interrupt a control transfer while the XVF keeps
        // running. Clear the bus once before the button task starts polling.
        if (i == 3) ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_master_bus_reset(s_i2c));
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    if (!s_xvf_ver) {
        ESP_LOGW(TAG, "XVF3800 at 0x%02X not ready, retrying during audio setup", XVF_ADDR);
    } else {  // the ring shows the puk starting at once (ring.h), until the UI's first frame
        ring::State starting;
        starting.starting = true;
        uint32_t leds[LED_COUNT];
        ring::frame(starting, 0, leds, LED_COUNT);
        set_leds(leds, LED_COUNT);
    }
    xTaskCreate(button_task, "button", 3072, nullptr, 5, nullptr);

    // On USB power: always at full speed, never asleep.
    esp_pm_config_t pm = {};
    pm.max_freq_mhz = pm.min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    if (esp_err_t e = esp_pm_configure(&pm); e != ESP_OK && e != ESP_ERR_NOT_SUPPORTED)
        ESP_LOGW(TAG, "power management: %s", esp_err_to_name(e));
    return init_lvgl();
}

esp_err_t init_audio(int) {
    esp_codec_dev_cfg_t dev = {};
    dev.dev_type = ESP_CODEC_DEV_TYPE_OUT;
    dev.codec_if = &s_aic_codec;
    dev.data_if = &s_data_if;
    s_spk = esp_codec_dev_new(&dev);
    dev.dev_type = ESP_CODEC_DEV_TYPE_IN;
    dev.codec_if = nullptr;  // the XVF3800's own gain control sets the mic's level
    s_mic = esp_codec_dev_new(&dev);
    if (!s_spk || !s_mic) return ESP_FAIL;
    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel = 1;
    fs.sample_rate = AUDIO_RATE;
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(s_spk, &fs) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL, TAG, "spk open");
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(s_mic, &fs) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL, TAG, "mic open");
    // The audio manager can lag behind the version and LED commands. Retry only the chip setup,
    // keeping the same I2S clocks and codecs running throughout.
    const int64_t deadline = esp_timer_get_time() + 2'000'000;
    int attempts = 0;
    bool logged = false;
    do {
        vTaskDelay(pdMS_TO_TICKS(100));
        ++attempts;
        if (!s_xvf_ver && !init_xvf()) continue;

        uint8_t op_l[2] = {};
        if (xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_L, op_l, 2) != 0) continue;
        int32_t asr_on = -1;
        const int ra = xvf_read(RES_AEC, CMD_AEC_ASROUTONOFF, (uint8_t*)&asr_on, 4);
        if (!logged) {
            log_xvf_audio(op_l, ra, asr_on);
            logged = true;
        }
        // Keep the post-processed communication beam on the left even during a chime check.
        const uint8_t comms[2] = {8, 0};
        const uint8_t one[4] = {1, 0, 0, 0};
        const uint8_t zero[1] = {0};
        const bool wl = xvf_write(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_L, comms, 2);
        const bool wr = route_right(3);
        const bool we = xvf_write(RES_PP, CMD_PP_ECHOONOFF, one, 4);
        const bool wn = xvf_write(RES_PP, CMD_PP_NLATTENONOFF, one, 4);
        const bool ws = xvf_write(RES_AEC, CMD_SHF_BYPASS, zero, 1);
        uint8_t op_l2[2] = {};
        const int rl2 = xvf_read(RES_AUDIO_MGR, CMD_AUDIO_MGR_OP_L, op_l2, 2);
        const bool left = wl && rl2 == 0 && memcmp(comms, op_l2, sizeof(comms)) == 0;
        ESP_LOGI(TAG, "XVF3800 aec set: wl=%d wr=%d we=%d wn=%d ws=%d -> L(%d)=(%u,%u) R(3,0)=%d attempt=%d",
                 wl, wr, we, wn, ws, rl2, op_l2[0], op_l2[1], wr, attempts);
        if (left && wr && we && wn && ws) {
            set_input_headroom();
            // The two-digit modes add the XVF's near-end speech detector during double-talk.
            // Keep both echo suppression stages enabled and the speaker gain independent of the mic.
            constexpr int32_t mode = 12;
            int32_t actual = -1;
            if (xvf_write(RES_PP, CMD_PP_DTSENSITIVE, (const uint8_t*)&mode, sizeof(mode)) &&
                xvf_read(RES_PP, CMD_PP_DTSENSITIVE, (uint8_t*)&actual, sizeof(actual)) == 0 && actual == mode) {
                ESP_LOGI(TAG, "XVF3800 double-talk mode=%ld", (long)actual);
            } else {
                ESP_LOGW(TAG, "XVF3800 double-talk mode unavailable");
            }
            select_beam();
            s_audio_on = true;
            return ESP_OK;
        }
    } while (esp_timer_get_time() < deadline);
    ESP_LOGE(TAG, "XVF3800 audio setup failed after %d attempts: expected L=(8,0) R=(3,0) with AEC", attempts);
    return ESP_FAIL;
}

esp_codec_dev_handle_t speaker() { return s_spk; }
esp_codec_dev_handle_t mic() { return s_mic; }
int mic_slots() { return 1; }
static const int16_t* right_frame(Right route) {
    if (s_right != route || s_right_count != 4 * I2S_FRAMES || s_mute ||
        esp_timer_get_time() < s_right_ready_us) return nullptr;
    return s_right16;
}
const int16_t* mic_residual() { return right_frame(Right::Residual); }
const int16_t* mic_asr() { return right_frame(Right::Asr); }
void set_mic_asr(bool enable) {
    std::lock_guard<std::mutex> lock(s_route_mu);
    if (s_want_asr == enable) return;
    s_want_asr = enable;
    if (!s_probe) select_beam();
}
void set_acoustic_probe(AcousticProbe probe) {
    std::lock_guard<std::mutex> lock(s_route_mu);
    if (probe) {
        s_right = Right::Unavailable;
        if (route_right(3)) s_probe = probe;
        else ESP_LOGW(TAG, "XVF3800 acoustic probe route unavailable");
    } else {
        s_probe = nullptr;
        select_beam();
    }
}
bool duplex() { return true; }
void set_mic_gain(int) {}  // the XVF3800's gain control
void set_mic_mute(bool on) {
    if (s_mute.exchange(on) == on) return;
    ESP_LOGI(TAG, "XVF3800 mute %s", on ? "on" : "off");
    xvf_set_mute(on);  // the button task puts it back should the chip change it
}
void set_ref_gain(int) {}  // no reference slot: the XVF3800 takes the speaker's signal itself

// I2S keeps running: the XVF3800 needs its clocks, and nothing here sleeps.
void audio_power(bool on) { s_audio_on = on; }

void set_brightness(int percent) { s_brightness = std::clamp(percent, 0, 100); }
int brightness() { return s_brightness; }

void set_leds(const uint32_t* rgb, int count) {
    if (!s_xvf || !rgb) return;
    if (!s_ring_ready) {
        const uint8_t pwr[2] = {GPO_LED_PWR, 1};
        const uint8_t mode = 5;  // LED_RING: per-LED colors from the host
        const bool wp = xvf_write(RES_GPO, CMD_GPO_WRITE, pwr, 2);
        const bool wm = xvf_write(RES_GPO, CMD_LED_EFFECT, &mode, 1);
        uint8_t g[5] = {}, eff = 0xFF;
        const int gr = xvf_read(RES_GPO, CMD_GPO_READ, g, 5);
        const int er = xvf_read(RES_GPO, CMD_LED_EFFECT, &eff, 1);
        ESP_LOGI(TAG, "XVF3800 leds init: pwr=%d mode=%d gpo(%d)=%02x,%02x,%02x,%02x,%02x eff(%d)=%u",
                 wp, wm, gr, g[0], g[1], g[2], g[3], g[4], er, eff);
        s_ring_ready = wp && wm;
        if (!s_ring_ready) return;
    }
    // Scale so raw WS2812 LEDs stay bright and legible without blinding at full brightness. A lit LED keeps a floor
    // (its brightest channel at LED_FLOOR, its hue kept), so the dot and the mic-off ring never go out at the lowest
    // brightness; a faint one (a tail, a breath's bottom) may.
    constexpr int LED_FLOOR = 12, LED_FLOOR_FROM = 32;
    const int scale = std::clamp(s_brightness, 20, 100);
    uint32_t scaled[LED_COUNT] = {};
    const int n = std::min(count, LED_COUNT);
    for (int i = 0; i < n; i++) {
        const uint32_t c = rgb[i];
        const int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, top = std::max({r, g, b});
        const bool floored = top >= LED_FLOOR_FROM && top * scale / 140 < LED_FLOOR;
        const int num = floored ? LED_FLOOR : scale, den = floored ? top : 140;
        // rgb[0] is the LED by the button: on the ring, LED_HOME.
        scaled[(LED_HOME + i) % LED_COUNT] = ((uint32_t)(r * num / den) << 16) | ((uint32_t)(g * num / den) << 8) |
                                             (uint32_t)(b * num / den);
    }
    if (s_leds_valid && memcmp(s_last_leds, scaled, sizeof(s_last_leds)) == 0) return;
    uint8_t payload[LED_COUNT * 4];
    for (int i = 0; i < LED_COUNT; i++) {
        payload[i * 4 + 0] = (uint8_t)(scaled[i] & 0xFF);
        payload[i * 4 + 1] = (uint8_t)((scaled[i] >> 8) & 0xFF);
        payload[i * 4 + 2] = (uint8_t)((scaled[i] >> 16) & 0xFF);
        payload[i * 4 + 3] = 0x00;
    }
    const uint8_t cmd = s_xvf_ver >= 0x010008 || s_xvf_ver == 0 ? CMD_LED_RING : CMD_LED_RING_PRE_108;
    const bool ok = xvf_write(RES_GPO, cmd, payload, sizeof(payload));
    static bool s_logged_lit = false;
    const bool any_lit = std::any_of(scaled, scaled + LED_COUNT, [](uint32_t c) { return c != 0; });
    if (!s_leds_valid || (!s_logged_lit && any_lit)) {
        ESP_LOGI(TAG, "XVF3800 leds write(cmd=%u): ok=%d c0=%06lx", cmd, ok, (unsigned long)scaled[0]);
        if (any_lit) s_logged_lit = true;
    }
    if (ok) {
#ifdef THEPUK_TEST_CONSOLE
        // Record transitions only after the controller accepted the LED write.
        static bool green = false;
        const uint32_t even = scaled[(LED_HOME + 1) % LED_COUNT];
        const bool lit = ((even >> 8) & 255) > (even & 255) && ((even >> 8) & 255) > (even >> 16);
        if (lit != green) {
            green = lit;
            ESP_LOGI(TAG, "XLled green=%d even=%06lx odd=%06lx", lit, (unsigned long)even, (unsigned long)scaled[LED_HOME]);
        }
#endif
        memcpy(s_last_leds, scaled, sizeof(s_last_leds));
        s_leds_valid = true;
    }
}

int battery_mv() { return 0; }
int battery_mv_now() { return 0; }
int battery_percent() { return -1; }
bool charging() { return false; }
bool on_cable() { return true; }
bool boot_button_down() { return s_button.load(); }
void set_ui_task_priority(int priority) {
    if (s_lv_task && priority > 0 && priority < configMAX_PRIORITIES) vTaskPrioritySet(s_lv_task, (UBaseType_t)priority);
}

// Never asleep (no battery: ext::has_sleep is false), so nothing wakes it either.
void doze(bool, bool) {}
bool touch_woke() { return false; }
bool boot_woke() { return false; }
void set_wake_cb(void (*)()) {}
void deep_sleep(bool) {
    ESP_LOGW(TAG, "deep sleep: this board doesn't sleep, restarting instead");
    esp_restart();
}
const char* woke_by() { return ""; }
void boost_cpu(bool) {}
void render_boost(bool) {}
void set_scrolling(bool) {}
TeStats te_stats() { return {}; }
void reset_te_stats() {}
bool lend_draw_buffer(bool) { return true; }  // nothing to lend: the drawing buffer is in PSRAM

}  // namespace board

#endif  // CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
