#pragma once

// Optional extension hooks for projects that embed this firmware.
// Standalone builds link ext_default.cpp (no-op defaults).

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <utility>
#include "bots.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "lvgl.h"
#include "net.h"
#include "ui.h"

namespace provider {
class Provider;
}

namespace ext {

// ---- Platform & UI capabilities ----
bool has_sleep();
bool has_device_controls();
bool can_sleep();
int wifi_signal_override();  // -1 = use hardware RSSI; 0..5 = ui::Wifi index
bool force_all_linked();
bool force_linked(const char* provider_id);
bool full_swipe_repaint();
// The build's name, as the settings' About page shows it over the firmware's version.
const char* product_name();

// ---- Lifecycle ----
void on_early_boot();
void on_boot();
void on_settings_loaded();
void on_settings_saved();
void on_net_started(const net::Callbacks& cb);
void on_wifi_down();
void on_tick(uint32_t now_ms);
void on_app_event(int code);
bool on_long_press();  // true if handled by extension
void on_interrupted();
void on_task_relayed();
void on_reply_audio(uint32_t ms);
// A turn's reply started to play, whatever the assistant (its first sentence; app task).
void on_reply();
// How each conversation the person opened (a tap on the idle screen) went, for an extension that counts them: Started
// when it opens, then one end: Answered once a reply has started to play in it, Failed when it ended in an error before
// any reply, Quiet when it ended with neither (nobody spoke, or the person left first). App task.
enum class Conversation { Started, Answered, Failed, Quiet };
void on_conversation(Conversation what);
// A question the extension asked on the screen (app::ask) was answered: once per question, No too when nobody answered
// in time or the question had to give way. App task.
void on_answer(int id, bool yes);

// ---- Crash reports (crash.h) ----
// The puck restarted after a crash and its record was just written (crash::record(); the core dump: crash::read_dump()).
// After ext::on_boot(), on the main task. Sending it is the extension's (crash::mark_sent() once sent); the default
// keeps it on the puck.
void on_crash_recorded(const std::string& record_json);

// ---- Input & audio hooks ----
bool touch_override(int32_t* x, int32_t* y, bool* pressed);
struct SocketTuning {
    int core = -1;
    int connect_priority = 4;
    bool resume_tls = true;
    bool psram_stack = true;  // the socket's task takes its stack from PSRAM (ws_esp.cpp)
};
SocketTuning socket_tuning();
void on_speaker_underrun();
void on_speaker_frame(const int16_t* pcm, size_t samples, bool active);
void on_mic_frame(int16_t* mic, int16_t* ref, size_t samples, float makeup, bool speaker_active);

// ---- Optional assistant access gate ----
// An account that says which assistants the puck turns on. Without one (the defaults): every assistant, no sign-in.
bool gate_enabled();
bool gate_claims_valid();  // what the account says can be gone by: signed in, and checked not too long ago
bool gate_allows(const char* provider_id);
// An assistant the gate doesn't allow still shows where one is chosen, to be got (gate_show_locked); false: it's left
// out there (the one in use always shows).
bool gate_offers(const char* provider_id);
std::string gate_account_name();
std::string gate_idle_hint();     // under the avatar, for the assistant in use when it isn't allowed
void gate_on_net_connected();     // the puck joined a network (app task): check the claims, ask for the sign-in
// An assistant that isn't allowed was asked for: the way to it, on the setup page (app::show_setup_qr).
void gate_show_locked(provider::Provider& p);
void gate_on_action();            // the gate's own settings page (gate_setting_title), its button
void gate_tick(bool idle, bool call_open, bool net_connected);
const char* gate_setting_title();
const char* gate_setting_button();
// The setup page may not change the puck's configuration yet (*err: why): everything but its Wi-Fi networks.
bool gate_blocks_config(std::string* err);
bool gate_blocks_provider_action(const char* provider_id, const std::string& action, std::string* err);
bool is_extra_account_id(const std::string& id);
bool handle_extra_account_state(const char* id, std::string* out);
// value: the request's whole JSON body, for the fields an action has beside "action".
bool handle_extra_account_action(const char* id, const std::string& action, const std::string& value, std::string* err);

// ---- Optional steps on the screen ----
// A path of steps the person walks elsewhere (a page, the cable), which the puck follows (ui::show_steps). Asked on the
// app task every second; false: none now. The app shows it only on an idle screen with nothing else up but the setup
// QRs, which it takes the place of (and comes before, when both are due), waking a screen that dimmed, and never to a
// guest of the settings lock. A tap puts it away until what it shows changes.
bool steps_wanted(ui::Steps* out);
// The first minutes' tutorial (ui::start_tutorial) waits while this is true: the extension's own setup is under way.
bool hold_tutorial();
// Alive (ui/alive.cpp, settings::Settings::alive): whether this puck may do small things by itself, and show the
// settings for it. false: never, and the settings Alive and Alive sounds don't show. Asked on the app task.
bool alive_allowed();

// ---- Optional remote setup QR ----
bool setup_qr_show(const std::string& title, const std::string& body, const std::string& url,
                   const std::string& reveal);
void setup_qr_tick(uint32_t now_ms);
void setup_qr_hide();

// ---- Setup portal customization ----
bool portal_index(httpd_req_t* req, const net::Callbacks& cb, esp_err_t* result);
const char* portal_page_sha256();  // "" = compute from embedded portal.html
std::string portal_net_extra_json();
std::string portal_state_extra_json();
int portal_extra_route_count();
void portal_register_routes(httpd_handle_t server, const net::Callbacks& cb);
const char* portal_device_noun();
// The settings lock (doc/settings-lock.md): whether a request came a way nobody else on the Wi-Fi can read (an
// encrypted relay, the puck's own setup hotspot). While locked, only those reach the setup page; the default (no
// relay) takes every request, so the page works on the local network with the PIN.
bool portal_trusted(httpd_req_t* req);
bool is_extra_secret_blob(const char* key);

// ---- Custom bot page renderer (ui::PageStyle::Custom) ----
struct PagePose {
    float cx, cy, size;
    uint32_t seed;
    ui::Face face;
    float mic, reply, send;
    float w[4];
    double t;
    bool still;
    int slot = -1;  // optional cache slot for the rendered avatar pose
    // The cable's moment (ui::charge; ui::SceneView says the same to a scene): the face lit from inside, 0 .. 1
    // (halfway to white at 1), below the line `fill` of the way up it (0 its bottom, 1 its top). cx, cy and size
    // already have its shake.
    float lit = 0, fill = 1;
};

struct PageRenderer {
    float rest_brief;
    float rest_convo;
    float extent;
    float convo_cx;
    float convo_cy;
    void (*draw)(lv_layer_t* layer, Shape shape, uint32_t color, const lv_image_dsc_t* photo,
                 const PagePose& pose, lv_opa_t opa);
    void (*draw_wave)(lv_layer_t* layer, const lv_area_t& area, uint32_t color, ui::Face face,
                      bool sending, float vis, const float* bars, int bar_count, uint32_t now_ms);
    uint32_t (*look)(Shape, const lv_image_dsc_t*, const PagePose&) = nullptr;
    bool (*prepare)(Shape, uint32_t) = nullptr;
    // Only these bodies (shape and colour, `n` of them) stay, the ones of the pages near the one on screen: what the
    // renderer kept for the others goes back. None when the pages aren't this renderer's.
    void (*keep)(const std::pair<Shape, uint32_t>* used, size_t n) = nullptr;
    // The avatars it brings, when it has some of its own (an assistant's renderer, Provider::page_renderer()): the
    // saved roster's word for one and back, and the colour one comes in when nothing else says.
    bool (*shape_from_key)(const char* key, Shape* out) = nullptr;
    const char* (*shape_key)(Shape) = nullptr;
    uint32_t (*shape_colour)(Shape) = nullptr;
};

const PageRenderer* custom_page_renderer();
bool custom_shape_from_str(const char* s, Shape* out);
const char* custom_shape_to_str(Shape s);

}  // namespace ext
