#include "app.h"
#include "audio.h"
#include "board.h"
#include "bots.h"
#include "crash.h"
#include "esp_log.h"
#include "ext.h"
#include "photos.h"
#include "settings.h"

static const char* TAG = "main";

extern "C" void app_main(void) {
    crash::init_log();  // first, so the log lines kept for a crash report include the start-up's
    settings::init();
    const bool crashed = crash::init();  // after a crash: its record, from what the restart kept
    ext::on_early_boot();
    bots::load();

    ESP_ERROR_CHECK(board::init());
    // GPIO0 low at reset means download mode, so "held during boot" is checked after init.
    // Settings-locked (doc/settings-lock.md): it starts normally; setup mode is the owner's (the settings PIN, then
    // the top button held 5 s).
    const bool setup = board::boot_button_down() && settings::value("setpin").empty();
    const Settings& st = settings::get();
    board::set_brightness(st.brightness);
    if (board::init_audio(st.mic_gain) != ESP_OK || audio::start(st.volume) != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed");
    }
    ext::on_boot();
    if (crashed) ext::on_crash_recorded(crash::record());
    photos::init("");  // the puck's "photos" partition
    app::start(setup);
    ESP_LOGI(TAG, "thepuk up");
}
