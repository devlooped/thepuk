#pragma once
// The screen lock (doc/screen-lock.md): a 4-digit PIN the puck asks for when it has been asleep. This keeps the PIN
// and the wrong tries; the app decides when the puck is locked, and ui/lockscreen.cpp draws the keypad.
//
// The PIN is never stored or sent as it is: a random salt and an iterated HMAC-SHA256 of it, sealed (secret.h) in
// NVS. Wrong tries are counted in NVS too, so a restart doesn't start the count again: from the 5th wrong one in a row
// each makes the next try wait, 30 s doubling each time, up to an hour. A right PIN starts the count again. The
// keypad and the setup page count on their own, so wrong PINs sent over the Wi-Fi never make the owner's keypad wait.
// Safe from any task.

#include <cstdint>
#include <string>
#include "pincode.h"

namespace screenlock {

constexpr int PIN_LEN = 4;

void init();  // after settings::init()

bool on();         // a PIN is set
int after_min();   // how long the screen is off before it locks: 0 = as soon as it goes off
bool valid_pin(const std::string& pin);  // exactly PIN_LEN digits
bool valid_after(int min);                // one of the setup page's choices (0, 5, 15, 60)

using Check = pincode::Check;
// A try on the keypad. Wait: tries are on hold (wait_ms()), the PIN not even looked at. Wrong counts towards the
// wait. With no PIN set, any PIN is Ok.
Check check(const std::string& pin);
uint32_t wait_ms();       // how long until the keypad takes the next try (0: now)
uint32_t page_wait_ms();  // the same for the setup page's "current PIN" (set, clear)
int fails();              // wrong tries in a row on the keypad

// The setup page. Changing the PIN or Lock after, or turning the lock off, needs the current PIN once a PIN is set
// (old). Turning it on needs no old PIN, but it doesn't turn on yet: the PIN waits (pending_ms) until it's typed on
// the puck's keypad (confirm), so someone else on the Wi-Fi can't lock the owner out. pin "" keeps the PIN (only
// after_min changes). On failure *status is the HTTP status and *err why (and *wait_s, for 429, the seconds to wait).
// owner: the setup page has the settings lock's PIN (doc/settings-lock.md "Both locks"): no old PIN needed.
bool set(const std::string& old, const std::string& pin, int after_min, int* status, std::string* err, uint32_t* wait_s,
         bool owner = false);
bool clear(const std::string& old, int* status, std::string* err, uint32_t* wait_s, bool owner = false);

// A PIN set on the setup page while the lock was off, waiting to be typed on the puck: how long it still waits (0:
// none; it waits a minute, and a restart drops it). confirm: the PIN typed on the keypad; Ok turns the lock on (a
// wrong one isn't a wrong try: try again). cancel_pending: the top button, on the puck.
uint32_t pending_ms();
Check confirm(const std::string& pin);
void cancel_pending();

// The test console (USB): the lock's wrong tries forgotten, as a right PIN would.
void forgive();

}  // namespace screenlock
