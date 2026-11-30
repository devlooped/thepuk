#include "pincode.h"

#include <algorithm>
#include <cstdlib>
#include "esp_log.h"
#include "esp_timer.h"
#include "secret.h"
#include "settings.h"
#include "util.h"

static const char* TAG = "pincode";

namespace {

// HMAC rounds for a new PIN: about 0.15 s per check on the puck. The record is sealed with this puck's own key
// (secret.h), so a copy of the flash can't be guessed at elsewhere anyway; the rounds only slow a host build's copy.
// A record from before (no rounds in it) was made with OLD_ROUNDS, and keeps working.
constexpr int ROUNDS = 1024;
constexpr int OLD_ROUNDS = 4096;
constexpr int FREE_FAILS = 4;  // the 5th wrong try in a row is the first that makes the next one wait
constexpr uint32_t FIRST_WAIT_MS = 30000;
constexpr uint32_t MAX_WAIT_MS = 3600000;

std::string hash_n(const std::string& salt, const std::string& pin, int rounds) {
    uint8_t h[32];
    util::hmac_sha256(salt.data(), salt.size(), pin.data(), pin.size(), h);
    for (int i = 1; i < rounds; i++) util::hmac_sha256(salt.data(), salt.size(), h, sizeof h, h);
    return std::string((const char*)h, sizeof h);
}

// The salt and hash kept at key, opened. False: none (or one this puck can't open).
bool open_record(const char* key, std::string* salt, std::string* h, int* rounds) {
    const std::string kept = settings::value(key);
    if (kept.empty()) return false;
    std::string plain;
    if (!secret::open(kept, &plain)) return false;
    const size_t dot = plain.find('.');
    if (dot == std::string::npos) return false;
    const size_t dot2 = plain.find('.', dot + 1);  // "salt.hash.rounds"; a record from before has no rounds
    *rounds = dot2 == std::string::npos ? OLD_ROUNDS : std::max(1, atoi(plain.c_str() + dot2 + 1));
    return util::base64_decode(plain.substr(0, dot), salt) &&
           util::base64_decode(plain.substr(dot + 1, dot2 == std::string::npos ? std::string::npos : dot2 - dot - 1), h) &&
           h->size() == 32;
}

uint32_t wait_for(int fails) {
    if (fails <= FREE_FAILS) return 0;
    const int doublings = std::min(fails - FREE_FAILS - 1, 10);
    return std::min<uint64_t>((uint64_t)FIRST_WAIT_MS << doublings, MAX_WAIT_MS);
}

void save_fails(pincode::Tries& t, int n) {
    t.fails = n;
    settings::set_value(t.key, n ? std::to_string(n) : std::string(), true);
}

}  // namespace

namespace pincode {

uint64_t now_ms() { return (uint64_t)(esp_timer_get_time() / 1000); }

bool valid(const std::string& pin, size_t len) {
    return pin.size() == len && std::all_of(pin.begin(), pin.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string new_salt() {
    uint8_t s[16];
    util::random_bytes(s, sizeof s);
    return std::string((const char*)s, sizeof s);
}

std::string hash(const std::string& salt, const std::string& pin) { return hash_n(salt, pin, ROUNDS); }

void store(const char* key, const std::string& salt, const std::string& h) {
    const std::string plain = util::base64((const uint8_t*)salt.data(), salt.size()) + "." +
                              util::base64((const uint8_t*)h.data(), h.size()) + "." + std::to_string(ROUNDS);
    settings::set_value(key, secret::seal(plain));
}

bool stored(const char* key) {
    std::string salt, h;
    int rounds;
    return open_record(key, &salt, &h, &rounds);
}

void erase(const char* key) { settings::set_value(key, "", true); }

bool same(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    uint8_t d = 0;
    for (size_t i = 0; i < a.size(); i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

void load(Tries& t) {
    t.fails = std::max(0, atoi(settings::value(t.key, "0").c_str()));
    t.wait_until = 0;
    if (const uint32_t w = wait_for(t.fails)) t.wait_until = now_ms() + w;
}

void forget(Tries& t) {
    if (t.fails) save_fails(t, 0);
    t.wait_until = 0;
}

uint32_t left_ms(const Tries& t) {
    const uint64_t now = now_ms();
    return t.wait_until > now ? (uint32_t)(t.wait_until - now) : 0;
}

Check check(const char* key, size_t len, const std::string& pin, Tries& t, const char* what) {
    std::string salt, h;
    int rounds = ROUNDS;
    if (!open_record(key, &salt, &h, &rounds)) return Check::Ok;
    if (left_ms(t)) return Check::Wait;
    if (valid(pin, len) && same(hash_n(salt, pin, rounds), h)) {
        forget(t);
        return Check::Ok;
    }
    save_fails(t, t.fails + 1);
    if (const uint32_t w = wait_for(t.fails)) t.wait_until = now_ms() + w;
    ESP_LOGW(TAG, "wrong %s %s (%d in a row)%s", what, t.where, t.fails, left_ms(t) ? ", tries wait" : "");
    return Check::Wrong;
}

}  // namespace pincode
