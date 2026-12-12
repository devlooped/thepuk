#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct WifiNet {
    std::string ssid;
    std::string pass;
    bool hotspot = false;  // a phone hotspot: used only when no home network is in range
    // The password before the last change, until the new one joins: tried when the new one is refused, so a password
    // changed here before the router's own keeps the puck on its network. Kept, never exported.
    std::string prev;
};

struct Settings {
    std::vector<WifiNet> wifis;  // remembered networks, in the order they were added
    std::string api_key;
    std::string tz = "UTC0";    // POSIX TZ string
    int volume = 70;
    int brightness = 50;
    int text_size = 1;          // UI text size: 0 Smaller (24 px), 1 Normal (30 px, default), 2 Larger (32 px)
    int mic_gain = 30;          // dB
    float speed = 1.0f;         // speech speed 0.7..1.5 for bots without their own voice speed
    bool show_words = false;    // normal mode: the bot's words flash in a pill while it speaks
    bool talk_over = true;      // talking over the bot interrupts it, where the mic has an echo canceller (audio.h)
    bool call_buttons = true;   // the call's Mute | Hang up pill on screen; off: only the top button (press mutes, hold hangs up)
    // Short sounds (audio::Earcon): a conversation's end, an error, the microphone off or on, a PIN key. The chime that
    // starts a conversation plays either way: it says the puck listens.
    bool sounds = true;
    // Alive (ui/alive.cpp): the bot does small things by itself (it knocks on the glass, hums, a bot next door peeks in,
    // it dreams while asleep on the cable), and its own quiet sounds, under Sounds. Only where ext::alive_allowed().
    bool alive = true;
    bool alive_sounds = true;
    // Minutes without a touch or a conversation (0 = never): light sleep (screen off, still on Wi-Fi, a tap
    // wakes it at once), then deep sleep (off but for the wake-up; a tap or BOOT restarts it in a few seconds).
    int light_sleep_min = 10;
    int deep_sleep_min = 60;
    std::string provider;       // active assistant provider id (provider.h)
    // Each provider's own settings are not here: it keeps them with value() / set_value() below.
    // What the puck has shown once and won't again (bits of settings::Seen). Kept, never exported.
    uint32_t seen = 0;
};

namespace settings {
// Settings::seen's bits.
enum Seen : uint32_t {
    SEEN_SETTINGS_HINT = 1u << 0,  // the ghost finger showing the settings' two swipes, the first time they open
    SEEN_FIRST_WIFI = 1u << 1,     // the setup QR was shown after the first Wi-Fi join
    SEEN_TUTORIAL = 1u << 2,       // the first bot's arrival and the lessons, ended or skipped (ui::start_tutorial)
    SEEN_PANEL_LABELS = 1u << 3,   // Volume and Brightness along the quick panel's arcs, the first time it opens
};
void init();                    // nvs_flash_init + load
// Erases everything the puck keeps (the "nvs" and "photos" partitions: its settings, Wi-Fi networks, sign-ins and
// keys, PINs and pictures) and restarts it as a new puck, with its setup hotspot. The firmware and the puck's own key
// (secret.h) stay. Any task but the LVGL one; it returns, and the restart follows in a moment.
void factory_reset();
Settings& get();
// IANA name ("Europe/Madrid") for the time zone picked in the portal, or "" for UTC and custom POSIX strings.
const char* iana_tz();
void save();
std::string to_json(bool include_secrets);
constexpr size_t MAX_WIFIS = 5;
// A WPA password the Wi-Fi chip can use: 8-63 printable ASCII characters, or 64 hex digits. "" (an open network)
// passes too. On failure *err says why.
bool wifi_pass_valid(const std::string& pass, std::string* err = nullptr);
// wifi_added: a network was added or its password changed. wifi_changed: any change to the saved list.
// On failure *err (if given) says why.
bool apply_json(const char* json, bool* wifi_added, bool* wifi_changed, bool* key_changed, std::string* err = nullptr);
// The puck joined that saved network with that password. When it is the saved one, the previous one (WifiNet::prev)
// has done its time and goes. On the app task. True: it went, and the list was saved.
bool wifi_joined(const std::string& ssid, const std::string& pass);

// Setup hotspot password: CONFIG_THEPUK_AP_PASSWORD if set (1-7 chars = open hotspot, ""), otherwise a random one
// made for this puck the first time it's needed and kept in NVS ("appw").
std::string setup_password();

// Erases the legacy "grokpuk" NVS namespace once migrated.
void forget_old_namespace();

// A provider's own settings (provider.h), each a string under its own NVS key. Read once, then cached; safe from
// any task. set_value() stores at once; an empty value with erase_empty removes the key, so a puck that never set it
// keeps exactly the keys it had. persist = false: for this run only.
std::string value(const char* key, const char* def = "");
void set_value(const char* key, const std::string& v, bool erase_empty = false, bool persist = true);

// Generic blobs stored in the same namespace (bot roster).
std::string load_blob(const char* key);
bool save_blob(const char* key, const std::string& value);
void erase_blob(const char* key);
}  // namespace settings
