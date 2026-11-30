#include "screenlock.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include "esp_log.h"
#include "esp_timer.h"
#include "secret.h"
#include "settings.h"
#include "util.h"

static const char* TAG = "screenlock";

namespace {

// NVS keys (settings::value): the sealed "salt.hash" (base64 both), the minutes, the wrong tries in a row on the
// keypad and on the setup page.
constexpr const char* K_PIN = "lockpin";
constexpr const char* K_AFTER = "lockafter";

// HMAC rounds for a new PIN: about 0.15 s per check on the puck. The record is sealed with this puck's own key
// (secret.h), so a copy of the flash can't be guessed at elsewhere anyway; the rounds only slow a host build's copy.
// A record from before (no rounds in it) was made with OLD_ROUNDS, and keeps working.
constexpr int ROUNDS = 1024;
constexpr int OLD_ROUNDS = 4096;
constexpr int FREE_FAILS = 4;         // the 5th wrong try in a row is the first that makes the next one wait
constexpr uint32_t FIRST_WAIT_MS = 30000;
constexpr uint32_t MAX_WAIT_MS = 3600000;

std::mutex s_mu;
bool s_on = false;  // a PIN is stored: kept here, as the app asks every tick

// Wrong tries in a row, and the wait they started: the keypad's and the setup page's each on their own, so someone on
// the Wi-Fi typing wrong PINs on purpose only slows the page, never the owner's keypad.
struct Tries {
    const char* key;  // NVS
    const char* where;
    int fails = 0;
    uint64_t wait_until = 0;  // esp_timer ms
};
Tries s_keypad{"lockfails", "on the puck"}, s_page{"lockfailsp", "on the setup page"};

// A PIN chosen on the setup page while the lock was off: it waits for the same PIN on the puck's keypad
// (screenlock.h confirm), so someone else on the Wi-Fi can't lock the owner out. In memory only: a restart drops it.
constexpr uint32_t CONFIRM_MS = 60000;
struct Pending {
    std::string salt, hash;
    int after = 0;
    uint64_t until = 0;  // esp_timer ms; 0: none
} s_pend;

uint64_t now_ms() { return (uint64_t)(esp_timer_get_time() / 1000); }

// The salt and hash of a new PIN, stored as the lock's PIN.
void store(const std::string& salt, const std::string& h) {
    const std::string plain = util::base64((const uint8_t*)salt.data(), salt.size()) + "." +
                              util::base64((const uint8_t*)h.data(), h.size()) + "." + std::to_string(ROUNDS);
    settings::set_value(K_PIN, secret::seal(plain));
    s_on = true;
}

std::string new_salt() {
    uint8_t s[16];
    util::random_bytes(s, sizeof s);
    return std::string((const char*)s, sizeof s);
}

// s_pend, dropped once its time is up.
bool pending_locked() {
    if (s_pend.until && now_ms() >= s_pend.until) {
        s_pend = Pending{};
        ESP_LOGI(TAG, "the new PIN wasn't typed on the puck in time: still off");
    }
    return s_pend.until != 0;
}

uint32_t wait_for(int fails) {
    if (fails <= FREE_FAILS) return 0;
    const int doublings = std::min(fails - FREE_FAILS - 1, 10);
    return std::min<uint64_t>((uint64_t)FIRST_WAIT_MS << doublings, MAX_WAIT_MS);
}

std::string hash(const std::string& salt, const std::string& pin, int rounds = ROUNDS) {
    uint8_t h[32];
    util::hmac_sha256(salt.data(), salt.size(), pin.data(), pin.size(), h);
    for (int i = 1; i < rounds; i++) util::hmac_sha256(salt.data(), salt.size(), h, sizeof h, h);
    return std::string((const char*)h, sizeof h);
}

// The stored salt and hash, opened. False: no PIN (or one this puck can't open).
bool stored(std::string* salt, std::string* h, int* rounds = nullptr) {
    const std::string kept = settings::value(K_PIN);
    if (kept.empty()) return false;
    std::string plain;
    if (!secret::open(kept, &plain)) return false;
    const size_t dot = plain.find('.');
    if (dot == std::string::npos) return false;
    const size_t dot2 = plain.find('.', dot + 1);  // "salt.hash.rounds"; a record from before has no rounds
    if (rounds) *rounds = dot2 == std::string::npos ? OLD_ROUNDS : std::max(1, atoi(plain.c_str() + dot2 + 1));
    return util::base64_decode(plain.substr(0, dot), salt) &&
           util::base64_decode(plain.substr(dot + 1, dot2 == std::string::npos ? std::string::npos : dot2 - dot - 1), h) &&
           h->size() == 32;
}

void save_fails(Tries& t, int n) {
    t.fails = n;
    settings::set_value(t.key, n ? std::to_string(n) : std::string(), true);
}

void forget_tries(Tries& t) {
    if (t.fails) save_fails(t, 0);
    t.wait_until = 0;
}

uint32_t left_ms(const Tries& t) {
    const uint64_t now = now_ms();
    return t.wait_until > now ? (uint32_t)(t.wait_until - now) : 0;
}

bool same(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    uint8_t d = 0;
    for (size_t i = 0; i < a.size(); i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

// A try, counted in t (the keypad's or the setup page's), with s_mu held.
screenlock::Check check_locked(const std::string& pin, Tries& t) {
    std::string salt, h;
    int rounds = ROUNDS;
    if (!stored(&salt, &h, &rounds)) return screenlock::Check::Ok;
    if (left_ms(t)) return screenlock::Check::Wait;
    if (screenlock::valid_pin(pin) && same(hash(salt, pin, rounds), h)) {
        forget_tries(t);
        return screenlock::Check::Ok;
    }
    save_fails(t, t.fails + 1);
    if (const uint32_t w = wait_for(t.fails)) t.wait_until = now_ms() + w;
    ESP_LOGW(TAG, "wrong PIN %s (%d in a row)%s", t.where, t.fails, left_ms(t) ? ", tries wait" : "");
    return screenlock::Check::Wrong;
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
            *wait_s = (left_ms(s_page) + 999) / 1000;
            *err = "Too many wrong PINs. Try again in a while.";
            return false;
        default:
            *status = 403;
            *err = "That isn't the puck's PIN.";
            *wait_s = (left_ms(s_page) + 999) / 1000;
            return false;
    }
}

}  // namespace

namespace screenlock {

void init() {
    std::lock_guard<std::mutex> lk(s_mu);
    // A restart in the middle of a wait doesn't shorten it: the whole wait again.
    for (Tries* t : {&s_keypad, &s_page}) {
        t->fails = std::max(0, atoi(settings::value(t->key, "0").c_str()));
        if (const uint32_t w = wait_for(t->fails)) t->wait_until = now_ms() + w;
    }
    std::string salt, h;
    s_on = stored(&salt, &h);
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

bool valid_pin(const std::string& pin) {
    return pin.size() == (size_t)PIN_LEN && std::all_of(pin.begin(), pin.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool valid_after(int min) { return min == 0 || min == 5 || min == 15 || min == 60; }

Check check(const std::string& pin) {
    std::lock_guard<std::mutex> lk(s_mu);
    return check_locked(pin, s_keypad);
}

uint32_t wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return left_ms(s_keypad);
}

uint32_t page_wait_ms() {
    std::lock_guard<std::mutex> lk(s_mu);
    return left_ms(s_page);
}

int fails() {
    std::lock_guard<std::mutex> lk(s_mu);
    return s_keypad.fails;
}

bool set(const std::string& old, const std::string& pin, int after, int* status, std::string* err, uint32_t* wait_s) {
    std::lock_guard<std::mutex> lk(s_mu);
    *status = 400;
    *wait_s = 0;
    if (!valid_after(after)) {
        *err = "Lock after: 0, 5, 15 or 60 minutes.";
        return false;
    }
    std::string salt, h;
    const bool had = stored(&salt, &h);
    if (!had && pin.empty()) {
        *err = "Choose a 4-digit PIN.";
        return false;
    }
    if (!pin.empty() && !valid_pin(pin)) {
        *err = "The PIN is 4 digits.";
        return false;
    }
    if (had && !check_old(old, status, err, wait_s)) return false;
    if (!had) {  // turning it on: only once the same PIN is typed on the puck (confirm)
        const std::string ns = new_salt();
        s_pend = Pending{ns, hash(ns, pin), after, now_ms() + CONFIRM_MS};
        ESP_LOGI(TAG, "a new PIN waits to be typed on the puck");
        return true;
    }
    if (!pin.empty()) {
        const std::string ns = new_salt();
        store(ns, hash(ns, pin));
    }
    settings::set_value(K_AFTER, after ? std::to_string(after) : std::string(), true);
    ESP_LOGI(TAG, "%s, locks %s", pin.empty() ? "PIN kept" : "PIN changed",
             after ? (std::to_string(after) + " min after the screen goes off").c_str() : "when the screen goes off");
    return true;
}

bool clear(const std::string& old, int* status, std::string* err, uint32_t* wait_s) {
    std::lock_guard<std::mutex> lk(s_mu);
    *status = 400;
    *wait_s = 0;
    std::string salt, h;
    if (stored(&salt, &h) && !check_old(old, status, err, wait_s)) return false;
    settings::set_value(K_PIN, "", true);
    settings::set_value(K_AFTER, "", true);
    s_on = false;
    s_pend = Pending{};
    forget_tries(s_keypad);
    forget_tries(s_page);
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
    if (!valid_pin(pin) || !same(hash(s_pend.salt, pin), s_pend.hash)) return Check::Wrong;
    store(s_pend.salt, s_pend.hash);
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
    forget_tries(s_keypad);
    forget_tries(s_page);
}

}  // namespace screenlock
