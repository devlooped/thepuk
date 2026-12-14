#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_codec_dev.h"
#include "lvgl.h"

// Waveshare ESP32-S3-Touch-AMOLED-1.43C
namespace board {

constexpr int LCD_W = 466;
constexpr int LCD_H = 466;

esp_err_t init();                 // power rails, I2C, display, touch, LVGL task, battery ADC
esp_err_t init_audio(int mic_gain_db);
void set_mic_gain(int db);        // live; 0..42 dB

void set_brightness(int percent); // 0..100
int brightness();

esp_codec_dev_handle_t speaker();
esp_codec_dev_handle_t mic();
// Number of interleaved 16-bit slots per sample read from mic(). On the Waveshare board this is 2:
// slot 0 is the mic and slot 1 is the ES7210 speaker reference used by the echo canceller.
int mic_slots();
bool duplex();                    // true when hardware provides an echo-cancelled / full-duplex mic path
void set_ref_gain(int db);        // the reference slot's own gain; 0..36 dB

int battery_mv();       // last reading (every 5 s), 0 if none
int battery_mv_now();   // a reading now (a burst of 16, a few ms), 0 if none
int battery_percent();  // 0..100, -1 without a battery (main/battery.h)
bool charging();        // the charger's status pin: true while it charges, false on battery and once full
bool on_cable();        // the cable is in: charging, or the battery full with the charger stopped (battery::Level)
bool boot_button_down();
void set_ui_task_priority(int priority);

// Sleep (app.cpp decides when). Light sleep: the display controller sleeps and nothing is drawn, and
// the processor sleeps between Wi-Fi beacons (still joined). The speaker and mic chips go off first, with audio::pause().
// A touch on the screen while it sleeps sets touch_woke() (unless touch_wakes is false: standby, where only the BOOT
// button counts); doze(false) brings the display back (still at brightness 0).
void doze(bool on, bool touch_wakes = true);
bool touch_woke();          // a touch since doze(true); clears it
bool boot_woke();           // a BOOT button press since doze(true); clears it
void set_wake_cb(void (*cb)());  // called from ISR on touch or BOOT button wake while dozing
void boost_cpu(bool on);    // hold CPU at max frequency during active bursts (calls, input)
void render_boost(bool on); // reference-counted CPU frequency boost during active rendering passes
struct TeStats {
    uint32_t frames = 0;               // multi-strip TE-synced frames completed
    uint32_t overruns = 0;             // frames whose final strip finished after scan #2 reached the top strip
    uint32_t max_frame_us = 0;         // longest TE-edge to last-strip-done duration (microseconds)
    int32_t worst_margin_us = 0;       // smallest (deadline - elapsed) across frames (negative = tore)
    uint32_t swipe_frames = 0;         // subset of frames rendered while pages were actively scrolling
    uint32_t swipe_overruns = 0;       // active-scroll frames that overran scan #2
    uint32_t swipe_max_frame_us = 0;   // longest active-scroll frame duration (microseconds)
    int32_t swipe_worst_margin_us = 0; // smallest margin across active-scroll frames
};
void set_scrolling(bool on);  // UI notifies board while horizontal page scrolling is active
TeStats te_stats();
void reset_te_stats();
void audio_power(bool on);  // speaker and mic chips off (amplifier off, I2S stopped) or back on; audio::pause() calls it
// Deep sleep: everything off but the wake-up circuit; a tap (if touch_wakes) or the BOOT button starts the puck again
// from scratch.
[[noreturn]] void deep_sleep(bool touch_wakes = true);
const char* woke_by();      // what woke it from deep sleep this boot: "tap", "button", or "" (it didn't sleep)

// The screen's second drawing buffer (18 KB of internal RAM) given up for a while, for something that can only use
// internal RAM (a radio's controller): LVGL then draws with one, a little slower. lend_draw_buffer(false) takes it
// back: false while the memory isn't there in one piece yet (try again later). Any task but the LVGL one.
bool lend_draw_buffer(bool lend);

// LVGL is not thread-safe: wrap every UI call made outside LVGL timers/events.
struct LvLock {
    LvLock() { lv_lock(); }
    ~LvLock() { lv_unlock(); }
    LvLock(const LvLock&) = delete;
    LvLock& operator=(const LvLock&) = delete;
};

}  // namespace board
