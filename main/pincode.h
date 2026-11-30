#pragma once
// What the puck's two PINs share (doc/screen-lock.md, doc/settings-lock.md): a PIN kept as a random salt and an
// iterated HMAC-SHA256 of it, sealed (secret.h) under one NVS key ("salt.hash.rounds", base64), never as it is; and
// wrong tries counted in NVS, so a restart doesn't start the count again: from the 5th wrong one in a row each makes
// the next try wait, 30 s doubling each time, up to an hour. A right PIN starts the count again.
//
// No state of its own and no lock: screenlock.cpp and settingslock.cpp each hold their mutex around these.

#include <cstddef>
#include <cstdint>
#include <string>

namespace pincode {

enum class Check { Ok, Wrong, Wait };

// Wrong tries in a row at one place (the keypad, the setup page), and the wait they started.
struct Tries {
    const char* key;    // NVS
    const char* where;  // for the log: "on the puck", "on the setup page"
    int fails = 0;
    uint64_t wait_until = 0;  // esp_timer ms
};

uint64_t now_ms();
bool valid(const std::string& pin, size_t len);  // exactly len digits
std::string new_salt();
std::string hash(const std::string& salt, const std::string& pin);  // with the rounds a new PIN gets
void store(const char* key, const std::string& salt, const std::string& h);
bool stored(const char* key);  // a PIN is kept there (and this puck can open it)
void erase(const char* key);
bool same(const std::string& a, const std::string& b);  // in constant time

void load(Tries& t);  // from NVS: a restart in the middle of a wait doesn't shorten it, the whole wait again
void forget(Tries& t);
uint32_t left_ms(const Tries& t);  // how long until t takes the next try (0: now)

// A try of pin against the PIN kept at key (len digits), counted in t. Wait: tries are on hold, the PIN not even
// looked at. With no PIN kept, any PIN is Ok. what names the PIN in the log.
Check check(const char* key, size_t len, const std::string& pin, Tries& t, const char* what);

}  // namespace pincode
