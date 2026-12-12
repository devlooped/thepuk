#include "settingslock.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <vector>
#include "esp_log.h"
#include "settings.h"
#include "ui.h"
#include "util.h"

static const char* TAG = "settingslock";

namespace {

// NVS keys (settings::value): the sealed PIN (pincode.h), the wrong tries on the keypad and on the setup page, the
// top volume, guests changing the Wi-Fi.
constexpr const char* K_PIN = "setpin";
constexpr const char* K_MAXVOL = "setmaxvol";
constexpr const char* K_GWIFI = "setgwifi";

constexpr uint32_t CONFIRM_MS = 60000;
constexpr uint64_t SESSION_IDLE_MS = 30 * 60000;
constexpr size_t MAX_SESSIONS = 4;

std::mutex s_mu;
bool s_on = false;
pincode::Tries s_keypad{"setfails", "on the puck"}, s_page{"setfailsp", "on the setup page"};

struct Pending {
    std::string salt, hash;
    int max_volume = 100;
    bool guest_wifi = false;
    uint64_t until = 0;  // esp_timer ms; 0: none
} s_pend;

struct Session {
    std::string token;
    uint64_t last = 0;
};
std::vector<Session> s_sessions;

using pincode::now_ms;

bool pending_locked() {
    if (s_pend.until && now_ms() >= s_pend.until) {
        s_pend = Pending{};
        ESP_LOGI(TAG, "the new settings PIN wasn't typed on the puck in time: still off");
    }
    return s_pend.until != 0;
}

void end_all() {
    if (!s_sessions.empty()) ESP_LOGI(TAG, "setup page sessions ended");
    s_sessions.clear();
}

void save_options(int max_volume, bool guest_wifi) {
    max_volume = std::clamp(max_volume, ui::LEVEL_MIN, 100);
    settings::set_value(K_MAXVOL, max_volume < 100 ? std::to_string(max_volume) : std::string(), true);
    settings::set_value(K_GWIFI, guest_wifi ? "1" : "", true);
}

std::string new_token() {
    uint8_t b[16];
    util::random_bytes(b, sizeof b);
    static const char* HEX = "0123456789abcdef";
    std::string t;
    for (uint8_t c : b) {
        t += HEX[c >> 4];
        t += HEX[c & 15];
    }
    return t;
}

}  // namespace

namespace settingslock {

void init() {
    std::lock_guard<std::mutex> lk(s_mu);
    pincode::load(s_keypad);
    pincode::load(s_page);
    s_on = pincode::stored(K_PIN);
    ESP_LOGI(TAG, "%s", s_on ? "on" : "off");
}

bool on() {
    std::lock_guard<std::mutex> lk(s_mu);
    return s_on;
}

bool valid_pin(const std::string& pin) { return pincode::valid(pin, PIN_LEN); }

int max_volume() {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (pending_locked()) return s_pend.max_volume;
    }
    const int v = atoi(settings::value(K_MAXVOL, "100").c_str());
    return v >= 1 && v <= 100 ? v : 100;
}

bool guest_wifi() {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (pending_locked()) return s_pend.guest_wifi;
    }
    return settings::value(K_GWIFI) == "1";
}

Check check(const std::string& pin) {
    std::lock_guard<std::mutex> lk(s_mu);
    return pincode::check(K_PIN, PIN_LEN, pin, s_keypad, "settings PIN");
}

uint32_t wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return pincode::left_ms(s_keypad);
}

Check unlock(const std::string& pin, std::string* session) {
    std::lock_guard<std::mutex> lk(s_mu);
    if (!s_on) return Check::Wrong;  // nothing to unlock: the page is open
    const Check c = pincode::check(K_PIN, PIN_LEN, pin, s_page, "settings PIN");
    if (c != Check::Ok) return c;
    if (s_sessions.size() >= MAX_SESSIONS)  // the one idle longest gives way
        s_sessions.erase(std::min_element(s_sessions.begin(), s_sessions.end(),
                                          [](const Session& a, const Session& b) { return a.last < b.last; }));
    s_sessions.push_back({new_token(), now_ms()});
    *session = s_sessions.back().token;
    ESP_LOGI(TAG, "setup page unlocked");
    return Check::Ok;
}

uint32_t page_wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return pincode::left_ms(s_page);
}

bool session_ok(const std::string& token) {
    if (token.size() != 32) return false;
    std::lock_guard<std::mutex> lk(s_mu);
    const uint64_t now = now_ms();
    s_sessions.erase(std::remove_if(s_sessions.begin(), s_sessions.end(),
                                    [&](const Session& s) { return now - s.last > SESSION_IDLE_MS; }),
                     s_sessions.end());
    for (Session& s : s_sessions) {
        if (pincode::same(s.token, token)) {
            s.last = now;
            return true;
        }
    }
    return false;
}

void end_session(const std::string& token) {
    std::lock_guard<std::mutex> lk(s_mu);
    s_sessions.erase(std::remove_if(s_sessions.begin(), s_sessions.end(),
                                    [&](const Session& s) { return pincode::same(s.token, token); }),
                     s_sessions.end());
}

bool set(const std::string& pin, int max_volume, bool guest_wifi, std::string* err) {
    std::lock_guard<std::mutex> lk(s_mu);
    if (!s_on && pin.empty()) {
        *err = "Choose an 8-digit settings PIN.";
        return false;
    }
    if (!pin.empty() && !valid_pin(pin)) {
        *err = "The settings PIN is 8 digits.";
        return false;
    }
    if (!s_on) {  // turning it on: only once the same PIN is typed on the puck (confirm)
        const std::string ns = pincode::new_salt();
        s_pend = Pending{ns, pincode::hash(ns, pin), std::clamp(max_volume, ui::LEVEL_MIN, 100), guest_wifi, now_ms() + CONFIRM_MS};
        ESP_LOGI(TAG, "a new settings PIN waits to be typed on the puck");
        return true;
    }
    if (!pin.empty()) {
        const std::string ns = pincode::new_salt();
        pincode::store(K_PIN, ns, pincode::hash(ns, pin));
        end_all();
        ESP_LOGI(TAG, "settings PIN changed");
    }
    save_options(max_volume, guest_wifi);
    return true;
}

void clear() {
    std::lock_guard<std::mutex> lk(s_mu);
    pincode::erase(K_PIN);
    settings::set_value(K_MAXVOL, "", true);
    settings::set_value(K_GWIFI, "", true);
    s_on = false;
    s_pend = Pending{};
    pincode::forget(s_keypad);
    pincode::forget(s_page);
    end_all();
    ESP_LOGI(TAG, "turned off");
}

uint32_t pending_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return pending_locked() ? (uint32_t)(s_pend.until - now_ms()) : 0;
}

Check confirm(const std::string& pin) {
    std::lock_guard<std::mutex> lk(s_mu);
    if (!pending_locked()) return Check::Wrong;
    if (!valid_pin(pin) || !pincode::same(pincode::hash(s_pend.salt, pin), s_pend.hash)) return Check::Wrong;
    pincode::store(K_PIN, s_pend.salt, s_pend.hash);
    save_options(s_pend.max_volume, s_pend.guest_wifi);
    s_on = true;
    s_pend = Pending{};
    end_all();  // a page left open from before the lock doesn't outlive it
    ESP_LOGI(TAG, "turned on (the PIN typed on the puck)");
    return Check::Ok;
}

void cancel_pending() {
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_pend.until) ESP_LOGI(TAG, "the new settings PIN was cancelled on the puck: still off");
    s_pend = Pending{};
}

void forgive() {
    std::lock_guard<std::mutex> lk(s_mu);
    pincode::forget(s_keypad);
    pincode::forget(s_page);
}

}  // namespace settingslock
