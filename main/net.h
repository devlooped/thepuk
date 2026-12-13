#pragma once

#include <functional>
#include <string>
#include <vector>

namespace net {

struct Callbacks {
    // Run fn synchronously on the app task (all bots/settings mutations happen there).
    void (*run_on_app)(const std::function<void()>& fn);
    void (*bots_changed)();                                // called on the app task
    void (*settings_changed)(bool wifi, bool key);         // called on the app task
    void (*state_changed)();                               // Wi-Fi up/down, setup mode (any task)
    bool (*busy)();                                        // a conversation is running (any task)
    bool (*radio_busy)();  // the radio must stay fully awake: a conversation or an open voice call (any task)
    // Each provider's account link (portal: /api/account/<provider>; provider.h ids). link_state runs on the app
    // task; link_action on any task.
    std::string (*link_state)(const char* provider);
    // login | cancel | sync | unlink | email | paste (value: the address, or what was pasted, for a provider that
    // signs in that way)
    bool (*link_action)(const char* provider, const std::string& action, const std::string& value, std::string* err);
    // What the setup page's QR on the puck was asked for, as JSON ({"kind","provider"}), "" for nothing: the page
    // opens there (portal: /api/state "setup_intent"). Runs on the app task.
    std::string (*setup_intent)();
};

void start(bool setup_mode, const Callbacks& cb);
void enter_setup();          // switch to AP+STA with the captive portal
bool setup_mode();
// A network was provisioned externally: setup mode ends as soon as the puck has joined.
void setup_done();
bool connected();
// net::start() has set up the network stack. Before it, opening a socket is an assert in lwIP rather than an error,
// so httpc and ws fail a request made that early (a task started before the network) instead of making it.
bool started();
int ap_clients();            // phones joined to the setup hotspot
int rssi();                  // Wi-Fi signal in dBm while joined, 0 if unknown
int rssi_avg();              // the same, averaged over the last ~20 s
bool time_valid();
std::string ip();            // STA IP, empty if not connected
std::string ssid();          // network currently joined, empty if not connected
void wifi_changed();         // the saved network list changed: re-pick without a reboot
// The settings' Wi-Fi page. networks(): the saved networks in range as the last scan saw them, in the order they were
// saved, the one joined always among them. look_for_networks() asks for a new scan: it runs when the puck is joined
// and nothing needs the radio (a scan leaves the channel for a few seconds, so not in a conversation or with a voice
// call open: the list then stays as it was), and ends in state_changed.
std::vector<std::string> networks();
void look_for_networks();
// Leave the network joined for that saved one, now, and stay on it: the puck doesn't roam away from it, to a home
// network or a stronger one, until its link drops. If it can't be joined, the usual pick takes over. False: not a
// saved network.
bool join_network(const std::string& ssid);
// A network was added on the setup hotspot's own page: once the page's reply has gone out, the puck moves to it
// (join_network: the pick after a restart could go back to the network it is on), and the hotspot closes once the
// puck is on Wi-Fi, a phone on it or not: its page is done. hold: the page goes on to another once the puck is on
// Wi-Fi, so the hotspot stays until release_setup() or SETUP_HOLD_MS, even with no phone on it for a moment (the
// join moves the hotspot to the network's channel, and a phone comes back to it). False: not a saved network.
constexpr int SETUP_HOLD_MS = 120000;
bool join_from_setup(const std::string& ssid, bool hold = false);
// A hotspot held by join_from_setup closes as soon as the puck is on Wi-Fi.
void release_setup();
std::string ap_ssid();
std::string ap_password();
std::string setup_url();     // optional direct setup URL override; "" on standalone puck
void apply_timezone(const std::string& tz);
std::string scan_json();     // nearby Wi-Fi networks as a JSON array, empty if the scan failed
// Check a network's password before it is saved: join it once and leave again (online, the puck drops its network
// for a few seconds and then rejoins it). Runs in the background; false with *err if it can't start now.
bool test_wifi(const std::string& ssid, const std::string& pass, std::string* err);
// The last check: {"ssid","state","reason"}, state "testing", "ok", "wrong_password", "not_found" or "failed";
// "null" before the first one.
std::string wifi_test_json();
void reboot_soon();          // restart after the current HTTP response has gone out
// Idle, the radio saves power (modem sleep); this keeps it fully awake for the next `seconds`.
void keep_radio_awake(int seconds);
// Setup mode, a password check, or keep_radio_awake() still running (the puck doesn't sleep meanwhile).
bool radio_kept_awake();
// Light sleep: pauses periodic signal polling and mDNS, puts Wi-Fi into max modem sleep, and parks the Wi-Fi task.
void set_dozing(bool on);
// Re-evaluates Wi-Fi power-save mode immediately (call when radio_busy() changes).
void update_radio_ps();

}  // namespace net
