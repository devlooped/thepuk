#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_codec_dev.h"
#include "lvgl.h"
#include "sdkconfig.h"

// The hardware, one implementation per board (Kconfig.board): board.cpp for the Waveshare ESP32-S3-Touch-AMOLED-1.43C,
// board_respeaker.cpp for the reSpeaker XVF3800 with a XIAO ESP32S3.
namespace board {

// The UI's canvas. A board without a screen keeps it: the UI runs as on the round screen, and nothing is drawn.
constexpr int LCD_W = 466;
constexpr int LCD_H = 466;

#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
constexpr bool HAS_SCREEN = false;   // no screen and no touch: the button is the only way in
constexpr bool HAS_BATTERY = false;  // on USB power: it never sleeps (ext::has_sleep)
#else
constexpr bool HAS_SCREEN = true;
constexpr bool HAS_BATTERY = true;
#endif

esp_err_t init();                 // power rails, I2C, display, touch, LVGL task, battery ADC
esp_err_t init_audio(int mic_gain_db);
void set_mic_gain(int db);        // live; 0..42 dB
// The mics off in the hardware itself, where a board has that (the reSpeaker: the XVF3800's X0D30, which also lights
// its red LED): kept as asked until asked otherwise, off at start. Nothing on a board without one.
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
void set_mic_mute(bool on);
#else
inline void set_mic_mute(bool) {}
#endif

void set_brightness(int percent); // 0..100
int brightness();

esp_codec_dev_handle_t speaker();
esp_codec_dev_handle_t mic();
// Number of interleaved 16-bit slots per sample read from mic(). On the Waveshare board this is 2:
// slot 0 is the mic and slot 1 is the ES7210 speaker reference used by the echo canceller. On the reSpeaker it is 1:
// the XVF3800 cancels the echo itself.
int mic_slots();
// Optional local measurement of a microphone before hardware echo cancellation. Samples arrive on the mic task.
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
constexpr bool HAS_ACOUSTIC_PROBE = true;
#else
constexpr bool HAS_ACOUSTIC_PROBE = false;
#endif
using AcousticProbe = void (*)(const int16_t*, size_t, int sample_rate);
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
void set_acoustic_probe(AcousticProbe probe);
// Mic task only, valid until its next read. Null during mute and the acoustic probe.
const int16_t* mic_residual();
// Select the native speech-recognition beam while idle. A probe takes priority.
void set_mic_asr(bool enable);
// Mic task only. 40 ms at 16 kHz, or null while unavailable or settling.
const int16_t* mic_asr();
#else
inline void set_acoustic_probe(AcousticProbe) {}
#endif
bool duplex();                    // true when hardware provides an echo-cancelled / full-duplex mic path
void set_ref_gain(int db);        // the reference slot's own gain; 0..36 dB

int battery_mv();       // last reading (every 5 s), 0 if none
int battery_mv_now();   // a reading now (a burst of 16, a few ms), 0 if none
int battery_percent();  // 0..100, -1 without a battery (main/battery.h)
bool charging();        // the charger's status pin: true while it charges, false on battery and once full
bool on_cable();        // the cable is in: charging, or the battery full with the charger stopped (battery::Level)
bool boot_button_down();  // the button the app calls BOOT: the Waveshare's BOOT, the reSpeaker's mute button
void set_ui_task_priority(int priority);

// Boards with an addressable LED ring instead of a screen (e.g. the reSpeaker's 12 LEDs), what ui/ring.h draws:
// rgb[0] is the LED nearest the button, the others clockwise from it, 0x00RRGGBB each, at full brightness; the board
// scales them by the brightness setting, keeping a lit LED visible at the lowest. No-op elsewhere.
constexpr int LED_COUNT = 12;
// The ring's own index of the LED nearest the button, where rgb[0] goes. The reSpeaker's count clockwise, and its LED 9
// is by the button (measured on the bench).
constexpr int LED_HOME = 9;
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
void set_leds(const uint32_t* rgb, int count);
#else
inline void set_leds(const uint32_t*, int) {}
#endif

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
