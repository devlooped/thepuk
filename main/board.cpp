#include "board.h"

// The Waveshare ESP32-S3-Touch-AMOLED-1.43C (Kconfig.board); board_respeaker.cpp is the other board.
#ifdef CONFIG_THEPUK_BOARD_WAVESHARE_AMOLED_143C

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include "battery.h"
#include "ext.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_pm.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "driver/rtc_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "src/display/lv_display_private.h"

static const char* TAG = "board";

namespace {

// Pins (Waveshare ESP32-S3-Touch-AMOLED-1.43C schematic / BSP)
constexpr gpio_num_t PIN_LCD_CS = GPIO_NUM_15;
constexpr gpio_num_t PIN_LCD_SCK = GPIO_NUM_14;
constexpr gpio_num_t PIN_LCD_D0 = GPIO_NUM_9;
constexpr gpio_num_t PIN_LCD_D1 = GPIO_NUM_10;
constexpr gpio_num_t PIN_LCD_D2 = GPIO_NUM_11;
constexpr gpio_num_t PIN_LCD_D3 = GPIO_NUM_12;
constexpr gpio_num_t PIN_LCD_RST = GPIO_NUM_13;
constexpr gpio_num_t PIN_LCD_TE = GPIO_NUM_8;
constexpr gpio_num_t PIN_I2C_SDA = GPIO_NUM_47;
constexpr gpio_num_t PIN_I2C_SCL = GPIO_NUM_48;
constexpr gpio_num_t PIN_TP_RST = GPIO_NUM_16;
constexpr gpio_num_t PIN_TP_INT = GPIO_NUM_17;  // the touch chip pulls it low on a touch (an RTC pin: wakes deep sleep)
constexpr gpio_num_t PIN_I2S_MCLK = GPIO_NUM_38;
constexpr gpio_num_t PIN_I2S_BCLK = GPIO_NUM_39;
constexpr gpio_num_t PIN_I2S_WS = GPIO_NUM_40;
constexpr gpio_num_t PIN_I2S_DOUT = GPIO_NUM_41;
constexpr gpio_num_t PIN_I2S_DIN = GPIO_NUM_42;
constexpr gpio_num_t PIN_PA_EN = GPIO_NUM_46;
constexpr gpio_num_t PIN_AUDIO_LDO = GPIO_NUM_18;
constexpr gpio_num_t PIN_BOOT = GPIO_NUM_0;
constexpr gpio_num_t PIN_CHARGE = GPIO_NUM_7;
constexpr adc_channel_t BAT_ADC_CH = ADC_CHANNEL_3;  // GPIO4

constexpr int AUDIO_RATE = 24000;
// Two 20-line DMA buffers (2 x 18 KB of internal RAM); 40 lines left Wi-Fi without memory on the board.
constexpr int LV_BUF_LINES = 20;

i2c_master_bus_handle_t s_i2c = nullptr;
i2c_master_dev_handle_t s_touch = nullptr;
esp_lcd_panel_io_handle_t s_io = nullptr;
esp_lcd_panel_handle_t s_panel = nullptr;
lv_display_t* s_disp = nullptr;
void* s_buf1 = nullptr;  // LVGL's drawing buffers (DMA, internal RAM); s_buf2 is null while lent
void* s_buf2 = nullptr;
size_t s_buf_bytes = 0;
int s_brightness = 50;

esp_codec_dev_handle_t s_spk = nullptr;
esp_codec_dev_handle_t s_mic = nullptr;
esp_codec_dev_sample_info_t s_mic_fs = {}, s_spk_fs = {};  // what they were opened with (audio_power reopens them)
bool s_audio_on = false;

// Sleep (board::doze / deep_sleep) and power management.
TaskHandle_t s_lv_task = nullptr;
std::atomic<bool> s_lv_paused{false};  // light sleep: the lvgl task draws nothing
std::atomic<bool> s_dozing_hw{false};  // light sleep armed on wake GPIOs (read in ISR)
std::atomic<bool> s_touch_woke{false};
std::atomic<bool> s_boot_woke{false};
std::atomic<bool> s_touch_dirty{true}; // edge seen on PIN_TP_INT while awake
void (*s_wake_cb)() = nullptr;
std::mutex s_buf2_mu;                  // guards s_buf2 and s_doze_freed_buf2 (always acquired before lv_lock)
std::atomic<bool> s_doze_freed_buf2{false};  // s_buf2 freed during doze for sleep retention RAM; retried on wake
bool s_touch_down = false;
int64_t s_touch_poll_until_us = 0;
int64_t s_touch_boost_until_us = 0;
esp_pm_lock_handle_t s_app_cpu_lock = nullptr;
esp_pm_lock_handle_t s_touch_cpu_lock = nullptr;
esp_pm_lock_handle_t s_render_cpu_lock = nullptr;
std::atomic<int> s_render_boost_cnt{0};
bool s_app_boosted = false;
bool s_touch_boosted = false;
esp_timer_handle_t s_batt_timer = nullptr;
int s_sent_level = -1;                 // brightness last sent to the panel (under the LVGL lock)
const char* s_woke_by = "";

adc_oneshot_unit_handle_t s_adc = nullptr;
adc_cali_handle_t s_cali = nullptr;
battery::Level s_batt;  // only the battery timer touches it
// The level across a restart: RTC memory keeps its contents through a software reset, not a power cut (then the
// magic and check don't match and the level starts from the voltage).
struct BattKeep {
    uint32_t magic;
    battery::Level::Saved saved;
    uint32_t check;
};
RTC_NOINIT_ATTR BattKeep s_batt_keep;
constexpr uint32_t BATT_KEEP_MAGIC = 0x42415431;  // "BAT1"
uint32_t batt_keep_check(const BattKeep& k) {
    return k.magic ^ (uint32_t)k.saved.shown * 2654435761u ^ (uint32_t)k.saved.jump_mv * 40503u ^ (k.saved.full ? 0x5A5A : 0);
}
std::atomic<int> s_batt_mv{0};
std::atomic<int> s_batt_pct{-1};
std::atomic<bool> s_batt_full{false};  // battery::Level::full(): on the cable with the charger stopped

const sh8601_lcd_init_cmd_t kLcdInit[] = {
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0x00}, 1, 0},  // dark until set_brightness
    {0x36, (uint8_t[]){0xC0}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 0},
    {0x11, (uint8_t[]){0x00}, 0, 100},
    // No display on (0x29) here: the panel's memory holds whatever it held at power-on (it showed as a white screen
    // with a black band). flush_cb turns the display on once the first frame is in it.
};
bool s_lit = false;  // the display is on (the first frame reached the panel)

uint32_t lv_tick_cb() { return (uint32_t)(esp_timer_get_time() / 1000); }

SemaphoreHandle_t s_te_sem = nullptr;
bool s_wait_te = false;  // set on LV_EVENT_RENDER_START; first flush_cb of the frame syncs to TE

// TE-synced multi-strip frame timing (kept in internal DRAM; updated on final strip DMA completion).
portMUX_TYPE s_te_mux = portMUX_INITIALIZER_UNLOCKED;
int64_t s_te_edge_us = 0;
int s_te_min_y1 = board::LCD_H;
bool s_te_last_inflight = false;
bool s_te_scrolling = false;
bool s_te_frame_scrolling = false;
board::TeStats s_te_stats{};
bool s_te_has_margin = false;
bool s_te_swipe_has_margin = false;

bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* ctx) {
    if (s_te_last_inflight) {
        s_te_last_inflight = false;
        const int64_t edge = s_te_edge_us;
        const int y_top = s_te_min_y1;
        const bool scrolling = s_te_frame_scrolling;
        if (edge > 0 && y_top < board::LCD_H) {
            const int64_t elapsed = esp_timer_get_time() - edge;
            // Scan #2 starts 16.67 ms after TE at y=465 and moves upward at ~28 lines/ms (~35 us/line conservative).
            const int64_t deadline = 16667 + (int64_t)(board::LCD_H - 1 - y_top) * 35;
            const int32_t margin = (int32_t)(deadline - elapsed);
            portENTER_CRITICAL_ISR(&s_te_mux);
            s_te_stats.frames++;
            if (elapsed > (int64_t)s_te_stats.max_frame_us) s_te_stats.max_frame_us = (uint32_t)elapsed;
            if (!s_te_has_margin || margin < s_te_stats.worst_margin_us) {
                s_te_stats.worst_margin_us = margin;
                s_te_has_margin = true;
            }
            if (margin < 0) s_te_stats.overruns++;
            if (scrolling) {
                s_te_stats.swipe_frames++;
                if (elapsed > (int64_t)s_te_stats.swipe_max_frame_us) s_te_stats.swipe_max_frame_us = (uint32_t)elapsed;
                if (!s_te_swipe_has_margin || margin < s_te_stats.swipe_worst_margin_us) {
                    s_te_stats.swipe_worst_margin_us = margin;
                    s_te_swipe_has_margin = true;
                }
                if (margin < 0) s_te_stats.swipe_overruns++;
            }
            portEXIT_CRITICAL_ISR(&s_te_mux);
        }
    }
    lv_display_flush_ready((lv_display_t*)ctx);
    return false;
}

void IRAM_ATTR te_isr(void*) {
    gpio_intr_disable(PIN_LCD_TE);
    BaseType_t woken = pdFALSE;
    if (s_te_sem) xSemaphoreGiveFromISR(s_te_sem, &woken);
    if (woken) portYIELD_FROM_ISR();
}

void wait_for_te(const lv_area_t* area, bool single_strip) {
    if (!s_te_sem || !s_lit) return;
    xSemaphoreTake(s_te_sem, 0);
    gpio_set_intr_type(PIN_LCD_TE, GPIO_INTR_POSEDGE);
    gpio_intr_enable(PIN_LCD_TE);
    const bool got = xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(20)) == pdTRUE;
    gpio_intr_disable(PIN_LCD_TE);
    gpio_set_intr_type(PIN_LCD_TE, GPIO_INTR_DISABLE);
    if (!got || single_strip) return;
    s_te_edge_us = esp_timer_get_time();
    // The panel is mounted rotated 180° (MADCTL 0xC0), so its physical 60 Hz scan runs bottom-to-top (y = 465 -> 0)
    // at ~28 lines/ms while our 40 MHz QSPI flushes chase bottom-to-top behind it at ~21 lines/ms. Wait just until
    // scan #1 clears strip 0 (area->y1..y2) so the whole frame finishes cleanly before scan #2 catches up.
    const int y1 = std::clamp<int>(area->y1, 0, board::LCD_H - 1);
    const int64_t chase_us = std::min<int64_t>(500 + (int64_t)(board::LCD_H - 1 - y1) * 35, 13000);
    const int64_t target_us = s_te_edge_us + chase_us;
    if (chase_us > 1500) vTaskDelay(pdMS_TO_TICKS((uint32_t)((chase_us - 1000) / 1000)));
    const int64_t rem = target_us - esp_timer_get_time();
    if (rem > 0) esp_rom_delay_us((uint32_t)rem);
}

// Split LVGL's invalidated areas into buffer-sized strips ordered bottom-to-top so flushes follow the panel's
// bottom-to-top scan order (MADCTL 0xC0) instead of colliding head-on.
void order_strips_bottom_up(lv_display_t* disp) {
    if (!disp || disp->inv_p == 0 || disp->render_mode != LV_DISPLAY_RENDER_MODE_PARTIAL || s_buf_bytes == 0) return;
    lv_area_t orig[LV_INV_BUF_SIZE];
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < disp->inv_p && cnt < LV_INV_BUF_SIZE; i++) {
        if (!disp->inv_area_joined[i]) orig[cnt++] = disp->inv_areas[i];
    }
    if (cnt == 0) return;
    std::sort(orig, orig + cnt, [](const lv_area_t& a, const lv_area_t& b) { return a.y2 > b.y2; });

    lv_area_t out[LV_INV_BUF_SIZE];
    uint32_t out_n = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        const lv_area_t& a = orig[i];
        const int32_t w = lv_area_get_width(&a);
        const int32_t h = lv_area_get_height(&a);
        if (w <= 0 || h <= 0) continue;
        const uint32_t stride = lv_draw_buf_width_to_stride((uint32_t)w, disp->color_format);
        int32_t step = stride ? (int32_t)(s_buf_bytes / stride) : h;
        step = std::min(step, h);
        if (step > 2) step &= ~1;
        if (step < 1) step = 1;
        const uint32_t need = (uint32_t)((h + step - 1) / step);
        if (out_n + need > LV_INV_BUF_SIZE) return;
        for (int32_t y2 = a.y2; y2 >= a.y1;) {
            const int32_t y1 = std::max(a.y1, y2 - step + 1);
            out[out_n++] = {a.x1, y1, a.x2, y2};
            y2 = y1 - 1;
        }
    }
    if (out_n == 0) return;
    for (uint32_t i = 0; i < out_n; i++) {
        disp->inv_areas[i] = out[i];
        disp->inv_area_joined[i] = 0;
    }
    disp->inv_p = out_n;
}

void flush_cb(lv_display_t* disp, const lv_area_t* area, uint8_t* px) {
#ifdef THEPUK_PROFILE
    profile::flushed(lv_area_get_size(area), area->y1, lv_area_get_width(area));
    profile::Scope prof_scope(5);
#endif
    lv_draw_sw_rgb565_swap(px, lv_area_get_size(area));
    if (s_wait_te) {
        s_wait_te = false;
        board::render_boost(false);  // let DFS drop to 80 MHz while sleeping for TE + scan chase
        wait_for_te(area, lv_display_flush_is_last(disp));
        board::render_boost(true);
    }
    if (s_te_edge_us > 0) {
        const int y1 = std::clamp<int>(area->y1, 0, board::LCD_H - 1);
        if (y1 < s_te_min_y1) s_te_min_y1 = y1;
        if (lv_display_flush_is_last(disp)) s_te_last_inflight = true;
    }
    const esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px);
    if (!s_lit && lv_display_flush_is_last(disp)) {  // waits for this strip to reach the panel first
        s_lit = true;
        esp_lcd_panel_disp_on_off(s_panel, true);
    }
    if (err != ESP_OK) {
        s_te_last_inflight = false;
        // No transfer means no on_color_trans_done: without this LVGL waits for the flush forever (seen on the
        // board: lvgl spinning in wait_for_flushing, the UI frozen, taps ignored).
        static int logged = 0;
        if (logged < 5) {
            logged++;
            ESP_LOGE(TAG, "display flush failed: %s", esp_err_to_name(err));
        }
        lv_display_flush_ready(disp);
    }
}

// The CO5300 needs 2-pixel aligned windows.
void rounder_cb(lv_event_t* e) {
    lv_area_t* a = (lv_area_t*)lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

// Boost CPU to max frequency for the duration of each LVGL render pass (skipped on static/empty ticks).
void render_start_cb(lv_event_t* e) {
    board::render_boost(true);
    order_strips_bottom_up((lv_display_t*)lv_event_get_target(e));
    s_te_edge_us = 0;
    s_te_min_y1 = board::LCD_H;
    s_te_frame_scrolling = s_te_scrolling;
    s_te_last_inflight = false;
    s_wait_te = true;
}
void render_ready_cb(lv_event_t*) {
    s_wait_te = false;
    board::render_boost(false);
}

void touch_boost(bool on) {
    if (!s_touch_cpu_lock || on == s_touch_boosted) return;
    if (on) esp_pm_lock_acquire(s_touch_cpu_lock);
    else esp_pm_lock_release(s_touch_cpu_lock);
    s_touch_boosted = on;
}

void touch_read_cb(lv_indev_t*, lv_indev_data_t* data) {
    static int32_t last_x = 0, last_y = 0;
    bool pressed = false;
    if (ext::touch_override(&last_x, &last_y, &pressed)) {
        data->point.x = last_x;
        data->point.y = last_y;
        data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        return;
    }
    const int64_t now_us = esp_timer_get_time();
    const bool dirty = s_touch_dirty.exchange(false, std::memory_order_relaxed);
    if (!dirty && !s_touch_down && gpio_get_level(PIN_TP_INT) != 0 && now_us >= s_touch_poll_until_us) {
        if (s_touch_boosted && now_us >= s_touch_boost_until_us) touch_boost(false);
        data->point.x = last_x;
        data->point.y = last_y;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(6);
#endif
    uint8_t reg = 0x02;
    uint8_t d[5] = {};
    data->state = LV_INDEV_STATE_RELEASED;
    if (s_touch && i2c_master_transmit_receive(s_touch, &reg, 1, d, sizeof(d), 20) == ESP_OK) {
        bool lifted = (d[1] >> 6) == 0x01;
        if ((d[0] & 0x0F) && !lifted) {
            int x = ((d[1] & 0x0F) << 8) | d[2];
            int y = ((d[3] & 0x0F) << 8) | d[4];
            // Panel is mounted rotated 180 degrees relative to the touch sensor.
            last_x = std::clamp(board::LCD_W - x, 0, board::LCD_W - 1);
            last_y = std::clamp(board::LCD_H - y, 0, board::LCD_H - 1);
            data->state = LV_INDEV_STATE_PRESSED;
        }
    }
    if (data->state == LV_INDEV_STATE_PRESSED) {
        s_touch_down = true;
        s_touch_poll_until_us = now_us + 250000;
        touch_boost(true);
        s_touch_boost_until_us = now_us + 800000;
    } else if (s_touch_down) {
        s_touch_down = false;
        s_touch_poll_until_us = now_us + 250000;
        s_touch_boost_until_us = now_us + 800000;
    } else if (dirty) {
        s_touch_poll_until_us = now_us + 100000;
    }
    if (s_touch_boosted && !s_touch_down && now_us >= s_touch_boost_until_us) touch_boost(false);
    data->point.x = last_x;
    data->point.y = last_y;
}

void try_reclaim_buf2() {
    std::lock_guard<std::mutex> buf_lk(s_buf2_mu);
    if (!s_doze_freed_buf2.load(std::memory_order_relaxed) || s_buf2 || s_lv_paused.load()) return;
    void* b2 = heap_caps_malloc(s_buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b2) return;
    {
        board::LvLock lk;
        if (s_disp) lv_display_set_buffers(s_disp, s_buf1, b2, s_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    }
    s_buf2 = b2;
    s_doze_freed_buf2.store(false, std::memory_order_relaxed);
    ESP_LOGI(TAG, "doze wake: second draw buffer reclaimed");
}

void lvgl_task(void*) {
    int64_t last_reclaim_us = 0;
    while (true) {
        if (s_lv_paused.load()) {  // light sleep: woken by doze(false)
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (s_doze_freed_buf2.load(std::memory_order_relaxed)) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us - last_reclaim_us >= 5000000LL) {
                last_reclaim_us = now_us;
                try_reclaim_buf2();
            }
        }
#ifdef THEPUK_PROFILE
        const int64_t t0 = esp_timer_get_time();
        lv_lock();
        if (s_lv_paused.load()) {
            lv_unlock();
            continue;
        }
        const int64_t t1 = esp_timer_get_time();
        profile::pass_begin();
        uint32_t wait = lv_timer_handler();
        lv_unlock();
        profile::lv_pass(esp_timer_get_time() - t1, t1 - t0);
#else
        lv_lock();
        if (s_lv_paused.load()) {
            lv_unlock();
            continue;
        }
        uint32_t wait = lv_timer_handler();
        lv_unlock();
#endif
        wait = std::clamp<uint32_t>(wait, 1, 30);
        vTaskDelay(pdMS_TO_TICKS(wait));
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
    return i2c_new_master_bus(&cfg, &s_i2c);
}

void IRAM_ATTR touch_isr(void*) {
    if (s_dozing_hw.load(std::memory_order_relaxed)) {
        gpio_intr_disable(PIN_TP_INT);
        s_touch_woke.store(true, std::memory_order_relaxed);
        if (s_wake_cb) s_wake_cb();
    } else {
        s_touch_dirty.store(true, std::memory_order_relaxed);
    }
}

void IRAM_ATTR boot_isr(void*) {
    gpio_intr_disable(PIN_BOOT);
    s_boot_woke.store(true, std::memory_order_relaxed);
    if (s_wake_cb) s_wake_cb();
}

void IRAM_ATTR charge_isr(void*) {
    gpio_intr_disable(PIN_CHARGE);
    if (s_wake_cb) s_wake_cb();
}

esp_err_t init_touch() {
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << PIN_TP_RST;
    io.mode = GPIO_MODE_OUTPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));

    // Awake: falling-edge interrupt tells touch_read_cb when to poll I2C (avoiding idle I2C polling and PM locks).
    // Light sleep: switched to low-level wakeup so a touch wakes the CPU and app task.
    gpio_config_t in = {};
    in.pin_bit_mask = 1ULL << PIN_TP_INT;
    in.mode = GPIO_MODE_INPUT;
    in.pull_up_en = GPIO_PULLUP_ENABLE;
    in.intr_type = GPIO_INTR_NEGEDGE;
    gpio_config(&in);
    esp_err_t e = gpio_install_isr_service(0);
    if (e == ESP_OK || e == ESP_ERR_INVALID_STATE) {
        gpio_isr_handler_add(PIN_TP_INT, touch_isr, nullptr);
        gpio_intr_enable(PIN_TP_INT);
        gpio_isr_handler_add(PIN_BOOT, boot_isr, nullptr);
        gpio_intr_disable(PIN_BOOT);
        gpio_isr_handler_add(PIN_CHARGE, charge_isr, nullptr);
        gpio_intr_disable(PIN_CHARGE);
        gpio_config_t te = {};
        te.pin_bit_mask = 1ULL << PIN_LCD_TE;
        te.mode = GPIO_MODE_INPUT;
        te.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&te);
        s_te_sem = xSemaphoreCreateBinary();
        gpio_isr_handler_add(PIN_LCD_TE, te_isr, nullptr);
        gpio_intr_disable(PIN_LCD_TE);
    }

    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = 0x15;
    dev.scl_speed_hz = 400000;
    return i2c_master_bus_add_device(s_i2c, &dev, &s_touch);
}

esp_err_t init_panel() {
    spi_bus_config_t bus = {};
    bus.sclk_io_num = PIN_LCD_SCK;
    bus.data0_io_num = PIN_LCD_D0;
    bus.data1_io_num = PIN_LCD_D1;
    bus.data2_io_num = PIN_LCD_D2;
    bus.data3_io_num = PIN_LCD_D3;
    bus.max_transfer_sz = board::LCD_W * LV_BUF_LINES * 2 + 64;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io = {};
    io.cs_gpio_num = PIN_LCD_CS;
    io.dc_gpio_num = -1;
    io.spi_mode = 0;
    io.pclk_hz = 40 * 1000 * 1000;
    io.trans_queue_depth = 4;
    io.lcd_cmd_bits = 32;
    io.lcd_param_bits = 8;
    io.flags.quad_mode = true;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io, &s_io));

    sh8601_vendor_config_t vendor = {};
    vendor.init_cmds = kLcdInit;
    vendor.init_cmds_size = sizeof(kLcdInit) / sizeof(kLcdInit[0]);
    vendor.flags.use_qspi_interface = 1;

    esp_lcd_panel_dev_config_t pc = {};
    pc.reset_gpio_num = PIN_LCD_RST;
    pc.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    pc.bits_per_pixel = 16;
    pc.vendor_config = &vendor;
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(s_io, &pc, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, 8, 0));
    return ESP_OK;
}

// What the screen shows from the moment it lights up until the UI is built on it: the puk's mark (the site's
// favicon: a dark disc with a violet ring and five voice-wave bars), centred on black. LVGL's own empty screen is
// white, and the start-up (audio, settings, the UI) takes a while.
void boot_logo_cb(lv_event_t* e) {
    lv_obj_t* scr = (lv_obj_t*)lv_event_get_current_target(e);
    if (lv_obj_get_child_count(scr) > 0) return;  // the UI is up
    lv_layer_t* layer = lv_event_get_layer(e);
    constexpr float S = 1.8f;  // pixels per unit of the mark's 100-unit box
    auto u = [](float v) { return (int32_t)lroundf(v * S); };
    const int32_t ox = (board::LCD_W - u(100)) / 2, oy = (board::LCD_H - u(100)) / 2;
    auto box = [&](float x, float y, float w, float h) {
        return lv_area_t{ox + u(x), oy + u(y), ox + u(x + w) - 1, oy + u(y + h) - 1};
    };

    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = lv_color_hex(0x0E0C17);
    d.bg_opa = LV_OPA_COVER;
    d.border_color = lv_color_hex(0x9B7CFF);
    d.border_width = u(7);
    d.border_opa = LV_OPA_COVER;
    lv_area_t disc = box(3.5f, 3.5f, 93, 93);  // r 43 with a 7-wide stroke on it
    lv_draw_rect(layer, &d, &disc);

    struct Bar { float x, y, h; uint32_t color; };
    for (const Bar& b : {Bar{22, 42, 16, 0xF2F0F8}, Bar{34.1f, 34, 32, 0xF2F0F8}, Bar{46.25f, 26.5f, 47, 0x5CF2C6},
                         Bar{58.4f, 34, 32, 0xF2F0F8}, Bar{70.5f, 42, 16, 0xF2F0F8}}) {
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.radius = LV_RADIUS_CIRCLE;
        r.bg_color = lv_color_hex(b.color);
        r.bg_opa = LV_OPA_COVER;
        lv_area_t a = box(b.x, b.y, 7.5f, b.h);
        lv_draw_rect(layer, &r, &a);
    }
}

esp_err_t init_lvgl() {
    lv_init();
    lv_tick_set_cb(lv_tick_cb);

    s_disp = lv_display_create(board::LCD_W, board::LCD_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    size_t buf_bytes = board::LCD_W * LV_BUF_LINES * 2;
    // Two DMA buffers let LVGL draw the next strip while the last one goes to the panel.
    void* b1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void* b2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b1 || !b2) return ESP_ERR_NO_MEM;
    s_buf1 = b1;
    s_buf2 = b2;
    s_buf_bytes = buf_bytes;
    lv_display_set_buffers(s_disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, nullptr);
    lv_display_add_event_cb(s_disp, render_start_cb, LV_EVENT_RENDER_START, nullptr);
    lv_display_add_event_cb(s_disp, render_ready_cb, LV_EVENT_RENDER_READY, nullptr);
    lv_obj_t* scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(scr, boot_logo_cb, LV_EVENT_DRAW_MAIN_END, nullptr);

    esp_lcd_panel_io_callbacks_t cbs = {};
    cbs.on_color_trans_done = on_color_trans_done;
    esp_lcd_panel_io_register_event_callbacks(s_io, &cbs, s_disp);

    lv_indev_t* indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    lv_indev_set_display(indev, s_disp);

    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12 * 1024, nullptr, 4, &s_lv_task, 1);
#ifdef THEPUK_PROFILE
    profile::start();
#endif
    return ESP_OK;
}

}  // namespace

bool board::lend_draw_buffer(bool lend) {
    if (!s_disp) return true;
    std::lock_guard<std::mutex> buf_lk(s_buf2_mu);
    if (lend) {
        s_doze_freed_buf2.store(false, std::memory_order_relaxed);  // caller now owns reclaiming it
        if (!s_buf2) return true;
        lv_lock();
        lv_display_set_buffers(s_disp, s_buf1, nullptr, s_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_unlock();
        vTaskDelay(pdMS_TO_TICKS(50));  // a strip may still be on its way to the panel from it
        heap_caps_free(s_buf2);
        s_buf2 = nullptr;
        ESP_LOGI(TAG, "drawing with one buffer: 18 KB of internal RAM lent");
        return true;
    }
    if (s_buf2) {
        s_doze_freed_buf2.store(false, std::memory_order_relaxed);
        return true;
    }
    void* b2 = heap_caps_malloc(s_buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b2) {
        ESP_LOGW(TAG, "the second drawing buffer isn't back yet: %u KB of DMA memory free, largest block %u KB",
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024));
        return false;
    }
    lv_lock();
    lv_display_set_buffers(s_disp, s_buf1, b2, s_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_unlock();
    s_buf2 = b2;
    s_doze_freed_buf2.store(false, std::memory_order_relaxed);
    ESP_LOGI(TAG, "drawing with two buffers again");
    return true;
}

namespace {

int read_battery_mv() {
    if (!s_adc) return 0;
    constexpr int N = 16;  // one reading is noisy: average a burst
    int sum = 0, got = 0;
    for (int i = 0; i < N; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, BAT_ADC_CH, &raw) == ESP_OK) sum += raw, got++;
    }
    if (!got) return 0;
    const int raw = sum / got;
    int mv = 0;
    if (s_cali) adc_cali_raw_to_voltage(s_cali, raw, &mv);
    else mv = raw * 3300 / 4095;
    return mv * 2;  // R5/R7: 200k/200k divider
}

// Every 5 s, whatever is on screen: the level needs a steady stream of readings (main/battery.h).
void battery_sample(void*) {
    const int mv = read_battery_mv();
    const bool chg = gpio_get_level(PIN_CHARGE) == 0;
    s_batt_mv = mv;
    s_batt_pct = s_batt.update(esp_timer_get_time() / 1000, mv, chg);
    s_batt_full = s_batt.full();
    s_batt_keep.magic = BATT_KEEP_MAGIC;
    s_batt_keep.saved = s_batt.save();
    s_batt_keep.check = batt_keep_check(s_batt_keep);
}

void init_battery() {
    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit, &s_adc) != ESP_OK) return;
    adc_oneshot_chan_cfg_t ch = {};
    ch.atten = ADC_ATTEN_DB_12;
    ch.bitwidth = ADC_BITWIDTH_12;
    adc_oneshot_config_channel(s_adc, BAT_ADC_CH, &ch);
    adc_cali_curve_fitting_config_t cal = {};
    cal.unit_id = ADC_UNIT_1;
    cal.chan = BAT_ADC_CH;
    cal.atten = ADC_ATTEN_DB_12;
    cal.bitwidth = ADC_BITWIDTH_12;
    if (adc_cali_create_scheme_curve_fitting(&cal, &s_cali) != ESP_OK) s_cali = nullptr;

    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << PIN_CHARGE) | (1ULL << PIN_BOOT);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);

    const esp_reset_reason_t why = esp_reset_reason();
    if (why != ESP_RST_POWERON && why != ESP_RST_BROWNOUT && s_batt_keep.magic == BATT_KEEP_MAGIC &&
        s_batt_keep.check == batt_keep_check(s_batt_keep)) {
        s_batt.resume(s_batt_keep.saved);
    }
    battery_sample(nullptr);
    esp_timer_create_args_t t = {};
    t.callback = battery_sample;
    t.name = "battery";
    if (esp_timer_create(&t, &s_batt_timer) == ESP_OK) esp_timer_start_periodic(s_batt_timer, 5ULL * 1000 * 1000);
}

}  // namespace

namespace board {

namespace {
void panel_cmd(uint8_t cmd) {
    if (s_io) esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (cmd << 8), nullptr, 0);
}
void pm_configure(bool light_sleep) {
    esp_pm_config_t pm = {};
    pm.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    // Awake: DFS between 80 MHz and max; light sleep: down to the 40 MHz crystal with CPU/modem power-down.
    pm.min_freq_mhz = light_sleep ? 40 : 80;
    pm.light_sleep_enable = light_sleep;
    if (esp_err_t e = esp_pm_configure(&pm); e != ESP_OK) ESP_LOGW(TAG, "power management: %s", esp_err_to_name(e));
}
}  // namespace

esp_err_t init() {
    // Back from deep sleep: the pins deep_sleep() held let go, and the wake-up pins become normal GPIOs again.
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1) {
        const uint64_t pins = esp_sleep_get_ext1_wakeup_status();
        s_woke_by = (pins & (1ULL << PIN_TP_INT)) ? "tap" : "button";
    }
    gpio_deep_sleep_hold_dis();
    for (gpio_num_t p : {PIN_PA_EN, PIN_AUDIO_LDO, PIN_TP_RST, PIN_LCD_RST}) gpio_hold_dis(p);
    for (gpio_num_t p : {PIN_BOOT, PIN_TP_INT})
        if (rtc_gpio_is_valid_gpio(p)) rtc_gpio_deinit(p);

    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << PIN_AUDIO_LDO;
    io.mode = GPIO_MODE_OUTPUT;
    gpio_config(&io);
    gpio_set_level(PIN_AUDIO_LDO, 1);

    ESP_ERROR_CHECK(init_i2c());
    init_battery();
    ESP_ERROR_CHECK(init_panel());
    if (init_touch() != ESP_OK) ESP_LOGE(TAG, "touch init failed");
    // Keep critical power/reset/wake pins in their normal GPIO state during light sleep (never float LDO/PA/reset).
    for (gpio_num_t p : {PIN_AUDIO_LDO, PIN_PA_EN, PIN_TP_RST, PIN_LCD_RST, PIN_BOOT, PIN_TP_INT, PIN_CHARGE})
        gpio_sleep_sel_dis(p);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "app_boost", &s_app_cpu_lock);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "touch_boost", &s_touch_cpu_lock);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "render_boost", &s_render_cpu_lock);
    ESP_ERROR_CHECK(init_lvgl());
    set_brightness(s_brightness);
    pm_configure(false);
    return ESP_OK;
}

void set_brightness(int percent) {
    s_brightness = std::clamp(percent, 0, 100);
    if (!s_io) return;
    uint8_t level = (uint8_t)(s_brightness * 255 / 100);
    // The panel IO isn't thread-safe: a command sent while the lvgl task is flushing a frame on the same SPI device
    // hung both tasks on the board. Holding the LVGL lock (recursive) keeps them apart.
    LvLock lk;
    if (s_sent_level == level) return;
    s_sent_level = level;
    esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (0x51 << 8), &level, 1);
}

void set_wake_cb(void (*cb)()) { s_wake_cb = cb; }

void boost_cpu(bool on) {
    if (!s_app_cpu_lock || on == s_app_boosted) return;
    if (on) esp_pm_lock_acquire(s_app_cpu_lock);
    else esp_pm_lock_release(s_app_cpu_lock);
    s_app_boosted = on;
}

void render_boost(bool on) {
    if (!s_render_cpu_lock) return;
    if (on) {
        esp_pm_lock_acquire(s_render_cpu_lock);
        s_render_boost_cnt.fetch_add(1, std::memory_order_release);
    } else {
        int c = s_render_boost_cnt.load(std::memory_order_acquire);
        while (c > 0 && !s_render_boost_cnt.compare_exchange_weak(c, c - 1, std::memory_order_acq_rel)) {}
        if (c > 0) esp_pm_lock_release(s_render_cpu_lock);
    }
}

void doze(bool on, bool touch_wakes) {
    if (on == s_lv_paused.load()) return;
    if (on) {
        {
            std::lock_guard<std::mutex> buf_lk(s_buf2_mu);
            bool freed = false;
            {
                LvLock lk;  // no frame on its way to the panel (see set_brightness)
                s_lv_paused = true;
                if (s_disp && s_buf2) {
                    lv_display_set_buffers(s_disp, s_buf1, nullptr, s_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
                    s_doze_freed_buf2.store(true, std::memory_order_relaxed);
                    freed = true;
                }
                panel_cmd(0x28);  // display off
                panel_cmd(0x10);  // sleep in
            }
            touch_boost(false);
            if (freed && s_buf2) {
                vTaskDelay(pdMS_TO_TICKS(30));  // wait for any in-flight DMA strip from s_buf2
                heap_caps_free(s_buf2);
                s_buf2 = nullptr;
            }
        }
        if (s_batt_timer) {
            esp_timer_stop(s_batt_timer);
            esp_timer_start_periodic(s_batt_timer, 60ULL * 1000 * 1000);
        }
        s_touch_woke = false;
        s_boot_woke = false;
        s_dozing_hw = true;
        gpio_intr_disable(PIN_TP_INT);
        gpio_wakeup_disable(PIN_TP_INT);
        if (touch_wakes) {  // standby: only the BOOT button wakes the processor
            gpio_set_intr_type(PIN_TP_INT, GPIO_INTR_LOW_LEVEL);
            gpio_wakeup_enable(PIN_TP_INT, GPIO_INTR_LOW_LEVEL);
            gpio_intr_enable(PIN_TP_INT);
        }
        gpio_set_intr_type(PIN_BOOT, GPIO_INTR_LOW_LEVEL);
        gpio_wakeup_enable(PIN_BOOT, GPIO_INTR_LOW_LEVEL);
        gpio_intr_enable(PIN_BOOT);
        gpio_intr_disable(PIN_CHARGE);
        gpio_wakeup_disable(PIN_CHARGE);
        if (gpio_get_level(PIN_CHARGE) != 0) {  // plugging in USB wakes light sleep so USB and mDNS come back
            gpio_set_intr_type(PIN_CHARGE, GPIO_INTR_LOW_LEVEL);
            gpio_wakeup_enable(PIN_CHARGE, GPIO_INTR_LOW_LEVEL);
            gpio_intr_enable(PIN_CHARGE);
        }
        esp_sleep_enable_gpio_wakeup();
        pm_configure(true);
    } else {
        pm_configure(false);
        s_dozing_hw = false;
        gpio_intr_disable(PIN_CHARGE);
        gpio_wakeup_disable(PIN_CHARGE);
        gpio_intr_disable(PIN_BOOT);
        gpio_wakeup_disable(PIN_BOOT);
        gpio_intr_disable(PIN_TP_INT);
        gpio_wakeup_disable(PIN_TP_INT);
        gpio_set_intr_type(PIN_TP_INT, GPIO_INTR_NEGEDGE);
        s_touch_dirty = true;
        s_touch_poll_until_us = esp_timer_get_time() + 250000;
        gpio_intr_enable(PIN_TP_INT);
        if (s_batt_timer) {
            esp_timer_stop(s_batt_timer);
            battery_sample(nullptr);
            esp_timer_start_periodic(s_batt_timer, 5ULL * 1000 * 1000);
        }
        {
            std::lock_guard<std::mutex> buf_lk(s_buf2_mu);
            if (s_doze_freed_buf2.load(std::memory_order_relaxed) && !s_buf2) {
                s_buf2 = heap_caps_malloc(s_buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
                if (s_buf2) {
                    s_doze_freed_buf2.store(false, std::memory_order_relaxed);
                } else {
                    ESP_LOGW(TAG, "doze wake: second draw buffer allocation failed, will retry");
                }
            }
            LvLock lk;
            if (s_disp && s_buf2)
                lv_display_set_buffers(s_disp, s_buf1, s_buf2, s_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
            panel_cmd(0x11);  // sleep out: the panel wants 120 ms before more commands
        }
        vTaskDelay(pdMS_TO_TICKS(120));
        // Boost CPU across the wake redraw and initial interaction window (lvgl_task is still paused here).
        touch_boost(true);
        s_touch_boost_until_us = esp_timer_get_time() + 800000;
        {
            LvLock lk;
            panel_cmd(0x29);  // display on
            s_sent_level = -1;  // send the brightness again
            lv_obj_invalidate(lv_screen_active());
            s_lv_paused = false;
        }
        if (s_lv_task) xTaskNotifyGive(s_lv_task);
    }
}

bool touch_woke() { return s_touch_woke.exchange(false); }
bool boot_woke() { return s_boot_woke.exchange(false); }

void audio_power(bool on) {
    if (!s_spk || !s_mic || on == s_audio_on) return;
    if (on) {
        // The speaker first. Opened first, the mic reconfigures the speaker's I2S channel for its own four slots,
        // and the speaker's open then sets it back: each time the channel's DMA buffers are freed and allocated
        // again in internal RAM, the first time four times as big (11 KB). When that allocation fails, esp_codec_dev
        // still enables the channel and the I2S driver reads a null descriptor (a crash on waking from light sleep
        // with internal RAM short). In this order neither channel's buffers change size, so nothing is allocated.
        if (esp_codec_dev_open(s_spk, &s_spk_fs) != ESP_CODEC_DEV_OK) ESP_LOGE(TAG, "audio on: speaker open failed");
        if (esp_codec_dev_open(s_mic, &s_mic_fs) != ESP_CODEC_DEV_OK) ESP_LOGE(TAG, "audio on: mic open failed");
    } else {
        // Closing them stops I2S (which keeps the processor out of light sleep), turns the amplifier off and puts
        // both codecs in standby. The gains and volume are set again on the way back (audio::resume).
        esp_codec_dev_close(s_spk);
        esp_codec_dev_close(s_mic);
    }
    s_audio_on = on;
}

void deep_sleep(bool touch_wakes) {
    ESP_LOGI(TAG, "deep sleep: %s wakes it", touch_wakes ? "a tap or the BOOT button" : "only the BOOT button");
    {
        LvLock lk;
        s_lv_paused = true;
        panel_cmd(0x28);
        panel_cmd(0x10);
    }
    audio_power(false);
    if (!touch_wakes && s_touch) {
        const uint8_t sleep_cmd[2] = {0xE5, 0x03};  // CST820 deep sleep (~1 uA); reset wakes it on next boot
        i2c_master_transmit(s_touch, sleep_cmd, sizeof(sleep_cmd), 20);
    }
    esp_wifi_stop();
    // Held through deep sleep: amplifier off, codecs unpowered, touch and panel out of reset (the touch chip has to
    // stay awake when touch_wakes is true).
    gpio_set_level(PIN_PA_EN, 0);
    gpio_set_level(PIN_AUDIO_LDO, 0);
    gpio_set_level(PIN_TP_RST, 1);
    for (gpio_num_t p : {PIN_PA_EN, PIN_AUDIO_LDO, PIN_TP_RST, PIN_LCD_RST}) gpio_hold_en(p);
    gpio_deep_sleep_hold_en();
    rtc_gpio_pullup_en(PIN_BOOT);
    rtc_gpio_pulldown_dis(PIN_BOOT);
    if (touch_wakes) {
        rtc_gpio_pullup_en(PIN_TP_INT);
        rtc_gpio_pulldown_dis(PIN_TP_INT);
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);  // keeps those pull-ups
    esp_sleep_enable_ext1_wakeup_io((1ULL << PIN_BOOT) | (touch_wakes ? 1ULL << PIN_TP_INT : 0), ESP_EXT1_WAKEUP_ANY_LOW);
    vTaskDelay(pdMS_TO_TICKS(50));  // the log line out
    // With pins held, esp_deep_sleep_start() asserts unless its caller's stack is in internal RAM, and the caller's
    // (the app task's) may be in PSRAM: it starts from a task of its own, whose stack xTaskCreate takes from internal
    // RAM. This one waits for the sleep.
    if (xTaskCreate([](void*) { esp_deep_sleep_start(); }, "deep_sleep", 4096, nullptr, configMAX_PRIORITIES - 1,
                    nullptr) != pdPASS) {
        ESP_LOGE(TAG, "deep sleep: no memory for its task, restarting instead");
        esp_restart();
    }
    for (;;) vTaskDelay(portMAX_DELAY);
}

const char* woke_by() { return s_woke_by; }

int brightness() { return s_brightness; }

esp_err_t init_audio(int mic_gain_db) {
    i2s_chan_handle_t tx = nullptr, rx = nullptr;
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 6;
    chan.dma_frame_num = 240;
    chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, &tx, &rx), TAG, "i2s channel");

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg.sample_rate_hz = AUDIO_RATE;
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_16BIT;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_16BIT;
    std_cfg.slot_cfg.ws_pol = false;
    std_cfg.slot_cfg.bit_shift = true;
    std_cfg.slot_cfg.left_align = true;
    std_cfg.gpio_cfg.mclk = PIN_I2S_MCLK;
    std_cfg.gpio_cfg.bclk = PIN_I2S_BCLK;
    std_cfg.gpio_cfg.ws = PIN_I2S_WS;
    std_cfg.gpio_cfg.dout = PIN_I2S_DOUT;
    std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;

    i2s_tdm_config_t tdm_cfg = {};
    tdm_cfg.clk_cfg.sample_rate_hz = AUDIO_RATE;
    tdm_cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
    tdm_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    tdm_cfg.clk_cfg.bclk_div = 8;
    tdm_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_16BIT;
    tdm_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    tdm_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    tdm_cfg.slot_cfg.slot_mask = (i2s_tdm_slot_mask_t)(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3);
    tdm_cfg.slot_cfg.ws_width = I2S_TDM_AUTO_WS_WIDTH;
    tdm_cfg.slot_cfg.ws_pol = false;
    tdm_cfg.slot_cfg.bit_shift = true;
    tdm_cfg.slot_cfg.left_align = false;
    tdm_cfg.slot_cfg.total_slot = I2S_TDM_AUTO_SLOT_NUM;
    tdm_cfg.gpio_cfg.mclk = PIN_I2S_MCLK;
    tdm_cfg.gpio_cfg.bclk = PIN_I2S_BCLK;
    tdm_cfg.gpio_cfg.ws = PIN_I2S_WS;
    tdm_cfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    tdm_cfg.gpio_cfg.din = PIN_I2S_DIN;

    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_tdm_mode(rx, &tdm_cfg), TAG, "i2s rx");

    audio_codec_i2s_cfg_t i2s_cfg = {};
    i2s_cfg.port = I2S_NUM_0;
    i2s_cfg.rx_handle = rx;
    i2s_cfg.tx_handle = tx;
    const audio_codec_data_if_t* data_if = audio_codec_new_i2s_data(&i2s_cfg);

    audio_codec_i2c_cfg_t i2c_cfg = {};
    i2c_cfg.port = I2C_NUM_0;
    i2c_cfg.addr = ES8311_CODEC_DEFAULT_ADDR;
    i2c_cfg.bus_handle = s_i2c;
    const audio_codec_ctrl_if_t* out_ctrl = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t* gpio_if = audio_codec_new_gpio();

    es8311_codec_cfg_t es8311 = {};
    es8311.ctrl_if = out_ctrl;
    es8311.gpio_if = gpio_if;
    es8311.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    es8311.pa_pin = PIN_PA_EN;
    es8311.use_mclk = true;
    es8311.hw_gain.pa_voltage = 5.0;
    es8311.hw_gain.codec_dac_voltage = 3.3;
    const audio_codec_if_t* out_codec = es8311_codec_new(&es8311);

    esp_codec_dev_cfg_t dev = {};
    dev.dev_type = ESP_CODEC_DEV_TYPE_OUT;
    dev.codec_if = out_codec;
    dev.data_if = data_if;
    s_spk = esp_codec_dev_new(&dev);

    i2c_cfg.addr = ES7210_CODEC_DEFAULT_ADDR;
    const audio_codec_ctrl_if_t* in_ctrl = audio_codec_new_i2c_ctrl(&i2c_cfg);
    es7210_codec_cfg_t es7210 = {};
    es7210.ctrl_if = in_ctrl;
    es7210.mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4;
    const audio_codec_if_t* in_codec = es7210_codec_new(&es7210);

    dev.dev_type = ESP_CODEC_DEV_TYPE_IN;
    dev.codec_if = in_codec;
    s_mic = esp_codec_dev_new(&dev);
    if (!s_spk || !s_mic) return ESP_FAIL;

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel = 4;
    // Of the ES7210's four slots: 0 is a mic, 1 the speaker reference (board.h MIC_SLOTS), 2 the second mic (not
    // used) and 3 isn't connected. Measured with noise playing: slot 1 follows the speaker and is silent otherwise,
    // slot 2 hears the room like slot 0.
    fs.channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
    fs.sample_rate = AUDIO_RATE;
    s_mic_fs = fs;
    fs.channel = 1;
    fs.channel_mask = 0;
    s_spk_fs = fs;
    // Open the speaker before the mic (same order as audio_power()) so the speaker's I2S channel isn't reconfigured
    // to 4 slots and back (which temporarily allocates an extra 11 KB DMA buffer in internal RAM).
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(s_spk, &s_spk_fs) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL, TAG, "spk open");
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(s_mic, &s_mic_fs) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL, TAG, "mic open");
    esp_codec_dev_set_in_channel_gain(s_mic, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), (float)mic_gain_db);
    s_audio_on = true;
    return ESP_OK;
}

esp_codec_dev_handle_t speaker() { return s_spk; }
esp_codec_dev_handle_t mic() { return s_mic; }
int mic_slots() { return 2; }
bool duplex() { return true; }

void set_mic_gain(int db) {
    if (s_mic) esp_codec_dev_set_in_channel_gain(s_mic, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), (float)db);
}

void set_ref_gain(int db) {
    if (s_mic) esp_codec_dev_set_in_channel_gain(s_mic, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1), (float)db);
}

int battery_mv() { return s_batt_mv.load(); }
int battery_mv_now() { return read_battery_mv(); }

bool charging() { return gpio_get_level(PIN_CHARGE) == 0; }
bool on_cable() { return charging() || s_batt_full.load(); }

int battery_percent() { return s_batt_pct.load(); }
void set_ui_task_priority(int priority) {
    if (s_lv_task && priority > 0 && priority < configMAX_PRIORITIES)
        vTaskPrioritySet(s_lv_task, (UBaseType_t)priority);
}

bool boot_button_down() { return gpio_get_level(PIN_BOOT) == 0; }

void set_scrolling(bool on) { s_te_scrolling = on; }

TeStats te_stats() {
    portENTER_CRITICAL(&s_te_mux);
    const TeStats out = s_te_stats;
    portEXIT_CRITICAL(&s_te_mux);
    return out;
}

void reset_te_stats() {
    portENTER_CRITICAL(&s_te_mux);
    s_te_stats = TeStats{};
    s_te_has_margin = false;
    s_te_swipe_has_margin = false;
    portEXIT_CRITICAL(&s_te_mux);
}

}  // namespace board

#endif  // CONFIG_THEPUK_BOARD_WAVESHARE_AMOLED_143C
