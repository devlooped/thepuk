#include "screenlock.h"

#include <cstdlib>
#include <mutex>
#include "esp_log.h"
#include "settings.h"

static const char* TAG = "screenlock";

namespace {

// NVS keys (settings::value): the sealed PIN (pincode.h), the minutes, the wrong tries in a row on the keypad and on
// the setup page.
constexpr const char* K_PIN = "lockpin";
constexpr const char* K_AFTER = "lockafter";

std::mutex s_mu;
bool s_on = false;  // a PIN is stored: kept here, as the app asks every tick

// Wrong tries in a row, and the wait they started: the keypad's and the setup page's each on their own, so someone on
// the Wi-Fi typing wrong PINs on purpose only slows the page, never the owner's keypad.
pincode::Tries s_keypad{"lockfails", "on the puck"}, s_page{"lockfailsp", "on the setup page"};

// A PIN chosen on the setup page while the lock was off: it waits for the same PIN on the puck's keypad
// (screenlock.h confirm), so someone else on the Wi-Fi can't lock the owner out. In memory only: a restart drops it.
constexpr uint32_t CONFIRM_MS = 60000;
struct Pending {
    std::string salt, hash;
    int after = 0;
    uint64_t until = 0;  // esp_timer ms; 0: none
} s_pend;

using pincode::now_ms;

// s_pend, dropped once its time is up.
bool pending_locked() {
    if (s_pend.until && now_ms() >= s_pend.until) {
        s_pend = Pending{};
        ESP_LOGI(TAG, "the new PIN wasn't typed on the puck in time: still off");
    }
    return s_pend.until != 0;
}

screenlock::Check check_locked(const std::string& pin, pincode::Tries& t) {
    return pincode::check(K_PIN, screenlock::PIN_LEN, pin, t, "PIN");
}

// The setup page's current PIN, when a PIN is set. False: *status and *err say why.
bool check_old(const std::string& old, int* status, std::string* err, uint32_t* wait_s) {
    if (old.empty()) {  // not a try: the page didn't ask for it yet
        *status = 403;
        *err = "Enter the current PIN first.";
        return false;
    }
    switch (check_locked(old, s_page)) {
        case screenlock::Check::Ok: return true;
        case screenlock::Check::Wait:
            *status = 429;
            *wait_s = (pincode::left_ms(s_page) + 999) / 1000;
            *err = "Too many wrong PINs. Try again in a while.";
            return false;
        default:
            *status = 403;
            *err = "That isn't the puck's PIN.";
            *wait_s = (pincode::left_ms(s_page) + 999) / 1000;
            return false;
    }
}

}  // namespace

namespace screenlock {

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

int after_min() {
    const int m = atoi(settings::value(K_AFTER, "0").c_str());
    return valid_after(m) ? m : 0;
}

bool valid_pin(const std::string& pin) { return pincode::valid(pin, PIN_LEN); }

bool valid_after(int min) { return min == 0 || min == 5 || min == 15 || min == 60; }

Check check(const std::string& pin) {
    std::lock_guard<std::mutex> lk(s_mu);
    return check_locked(pin, s_keypad);
}

uint32_t wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return pincode::left_ms(s_keypad);
}

uint32_t page_wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return pincode::left_ms(s_page);
}

int fails() {
    std::lock_guard<std::mutex> lk(s_mu);
    return s_keypad.fails;
}

bool set(const std::string& old, const std::string& pin, int after, int* status, std::string* err, uint32_t* wait_s,
         bool owner) {
    std::lock_guard<std::mutex> lk(s_mu);
    *status = 400;
    *wait_s = 0;
    if (!valid_after(after)) {
        *err = "Lock after: 0, 5, 15 or 60 minutes.";
        return false;
    }
    const bool had = pincode::stored(K_PIN);
    if (!had && pin.empty()) {
        *err = "Choose a 4-digit PIN.";
        return false;
    }
    if (!pin.empty() && !valid_pin(pin)) {
        *err = "The PIN is 4 digits.";
        return false;
    }
    if (had && !owner && !check_old(old, status, err, wait_s)) return false;
    if (!had) {  // turning it on: only once the same PIN is typed on the puck (confirm)
        const std::string ns = pincode::new_salt();
        s_pend = Pending{ns, pincode::hash(ns, pin), after, now_ms() + CONFIRM_MS};
        ESP_LOGI(TAG, "a new PIN waits to be typed on the puck");
        return true;
    }
    if (!pin.empty()) {
        const std::string ns = pincode::new_salt();
        pincode::store(K_PIN, ns, pincode::hash(ns, pin));
        s_on = true;
    }
    settings::set_value(K_AFTER, after ? std::to_string(after) : std::string(), true);
    ESP_LOGI(TAG, "%s, locks %s", pin.empty() ? "PIN kept" : "PIN changed",
             after ? (std::to_string(after) + " min after the screen goes off").c_str() : "when the screen goes off");
    return true;
}

bool clear(const std::string& old, int* status, std::string* err, uint32_t* wait_s, bool owner) {
    std::lock_guard<std::mutex> lk(s_mu);
    *status = 400;
    *wait_s = 0;
    if (pincode::stored(K_PIN) && !owner && !check_old(old, status, err, wait_s)) return false;
    pincode::erase(K_PIN);
    settings::set_value(K_AFTER, "", true);
    s_on = false;
    s_pend = Pending{};
    pincode::forget(s_keypad);
    pincode::forget(s_page);
    ESP_LOGI(TAG, "turned off");
    return true;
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
    s_on = true;
    settings::set_value(K_AFTER, s_pend.after ? std::to_string(s_pend.after) : std::string(), true);
    ESP_LOGI(TAG, "turned on (the PIN typed on the puck), locks %s",
             s_pend.after ? (std::to_string(s_pend.after) + " min after the screen goes off").c_str() : "when the screen goes off");
    s_pend = Pending{};
    return Check::Ok;
}

void cancel_pending() {
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_pend.until) ESP_LOGI(TAG, "the new PIN was cancelled on the puck: still off");
    s_pend = Pending{};
}

void forgive() {
    std::lock_guard<std::mutex> lk(s_mu);
    pincode::forget(s_keypad);
    pincode::forget(s_page);
}

}  // namespace screenlock
