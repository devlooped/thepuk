#pragma once
// The settings lock (doc/settings-lock.md): the puck keeps talking, and only its owner changes it. One secret, an
// 8-digit settings PIN, on the puck's keypad and on the setup page; kept as the screen lock's PIN is (pincode.h), with
// its own wrong tries on the keypad and on the page. This keeps the PIN, the owner's options and the setup page's
// sessions; the app decides what's closed on the puck (app.cpp), the portal what answers (portal.cpp).
// Safe from any task.

#include <cstdint>
#include <string>
#include "pincode.h"

namespace settingslock {

constexpr int PIN_LEN = 8;
using Check = pincode::Check;

void init();  // after settings::init()

bool on();
bool valid_pin(const std::string& pin);  // exactly PIN_LEN digits
int max_volume();   // the top volume guests can set, ui::LEVEL_MIN..100 (100: no limit); while a PIN waits (pending_ms), its choice
bool guest_wifi();  // guests can switch saved networks and add one (never forget one); while a PIN waits, its choice

// The keypad: the settings PIN typed on the puck. Wait: tries are on hold (wait_ms()), the PIN not even looked at.
Check check(const std::string& pin);
uint32_t wait_ms();

// The setup page: the PIN gives a session (a random token the page sends with each request, `s`), which lasts until
// the page is idle for 30 minutes, or the lock is turned on or off or its PIN changes (every session ends then).
Check unlock(const std::string& pin, std::string* session);
uint32_t page_wait_ms();
bool session_ok(const std::string& token);  // and keeps it alive
void end_session(const std::string& token);

// The setup page (with a session once it's on). Turning it on doesn't lock yet: the PIN waits (pending_ms) until it's
// typed on the puck's keypad (confirm), so someone on the Wi-Fi can't lock a puck they don't have in hand. pin ""
// keeps the PIN (only the options change). On failure *err says why.
bool set(const std::string& pin, int max_volume, bool guest_wifi, std::string* err);
void clear();

// A PIN chosen on the setup page while it was off, waiting to be typed on the puck: how long it still waits (0: none;
// it waits a minute, and a restart drops it). confirm: Ok turns the lock on (a wrong one isn't a wrong try).
uint32_t pending_ms();
Check confirm(const std::string& pin);
void cancel_pending();

void forgive();  // the test console (USB): the wrong tries forgotten

}  // namespace settingslock
