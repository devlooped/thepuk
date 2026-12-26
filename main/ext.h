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
struct cJSON;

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
// Optional device-identity line shown below the commit/date on the About page. Default: empty.
std::string about_device();

// ---- Lifecycle ----
void on_early_boot();
void on_boot();
void on_settings_loaded();
void on_settings_saved();
void on_net_started(const net::Callbacks& cb);
void on_wifi_down();
void on_tick(uint32_t now_ms);
// Define THEPUK_LOCAL_CONTROL on the core and supply both hooks to opt in.
#ifdef THEPUK_LOCAL_CONTROL
// App task. An extension may listen locally for the indicated action. Disarm
// discards pending matches. Listening keeps the mic awake without opening capture.
enum class VoiceAction { None, Call, HangUp };
enum class VoiceState { Off, Listening, Matched };
VoiceState voice_control(VoiceAction allowed);
// Mic task, after echo suppression. Local use only, also while idle. Zero samples marks a chime gap.
void on_local_audio(const int16_t* pcm, size_t samples);
#endif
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

// ---- Optional settings of the extension's own ----
// Up to 3 on/off settings on the puck's settings, after Sounds (ui::Setting::Toggle1..3): the extension fills the
// ones there are now (out[0..TOGGLES_MAX-1]), each with its name, its glyph and whether it is on; one left without a
// name isn't shown. Asked on the app task whenever the settings are built. Default: none.
struct Toggle {
    const char* title = "";
    ui::ToggleIcon icon = ui::ToggleIcon::Spark;
    bool on = false;
};
constexpr int TOGGLES_MAX = 3;
void toggles(Toggle* out);
void set_toggle(int i, bool on);  // one was switched on the puck; app task. Keeping it is the extension's.
// The same settings for the setup page, which reads and saves them with the puck's own: added to the JSON it reads,
// and taken from what it saved. Keeping them is the extension's (settings::load_int, settings::save_int).
void settings_to_json(cJSON* o);
void settings_from_json(const cJSON* o);

// ---- Optional: the screen's rest ----
// The time untouched after which the screen goes dark, ms: an extension may shorten it. Default: as given.
uint32_t screen_off_ms(uint32_t ms);
// The screen is about to go dark on the cable, with nothing on it but the home screen (no conversation, no notice,
// no lock, not standby): an extension may keep it dim instead for a while. rest_dim_begin: true to keep it dim for
// up to *ms; rest_dim_wanted: asked each tick while it lasts, false ends it; rest_dim_end: it is over (its time, or
// something else took the screen), and dark now. A wake ends it without that call (HomeBot::woke). App task.
// Default: dark at once.
bool rest_dim_begin(uint32_t* ms);
bool rest_dim_wanted();
void rest_dim_end();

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
    // For what an extension puts on an avatar (Wear), fitted to it:
    // What it stays off: the avatar's eyes and what it wears on them, as up to 4 discs (x, y, r each, in the pose's
    // size from its middle, y down) written to xyr. Returns how many; -1: nothing is put on it (it has its own on its
    // head). nullptr: none.
    int (*eyes)(Shape, float* xyr) = nullptr;
    // Its picture's coverage, the outline a thing is seated on: n x n bytes, one a pixel (over 128: the avatar), a
    // pixel 1/n of the pose's size, row mid at the pose's middle. nullptr: a round head of the pose's size.
    const uint8_t* (*mask)(Shape, int* n, float* mid) = nullptr;
};

const PageRenderer* custom_page_renderer();
bool custom_shape_from_str(const char* s, Shape* out);
const char* custom_shape_to_str(Shape s);

// ---- Optional: the home screen's bot, moved and dressed by the extension ----
// What an extension makes the bot on the home screen do by itself. All on the UI task, under its lock (board::LvLock);
// any may be nullptr.
struct HomeBot {
    // Once, after the core's own layers over the home screens (the tab, the cable's moment) and before its panels:
    // for an object of its own over the home screens.
    void (*init)(lv_obj_t* screen) = nullptr;
    void (*tick)() = nullptr;             // every home tick (33 ms)
    ui::FaceFx (*fx)() = nullptr;         // what the face of the page on screen does now
    bool (*moving)() = nullptr;           // something of it plays: the face is drawn every frame, dimmed or not
    void (*pressed)() = nullptr;          // a finger came down on the home screen, awake
    bool (*tapped)() = nullptr;           // that touch, as a tap: true when it took it (no conversation opens)
    void (*settled)(int page) = nullptr;  // the pages settled on this one
    void (*woke)(bool touch) = nullptr;   // the screen came on: a touch woke it, or the extension did (app::wake_quietly)
    void (*dimmed)() = nullptr;           // the screen dimmed or went off
};
const HomeBot* home_bot();  // nullptr (the default): none

// A face the home screen draws, for what an extension puts on it (Wear): a bot page's one face (not a group's, not a
// picture, not while it is the thinking dots), or a scene's (ui::avatar_at).
struct WornFace {
    uint32_t slot = 0;                        // which: a bot page's index * 2, a scene's 0x10000 + its page
    bool here = false;                        // the page on screen, not one next to it
    Shape shape = Shape::Circle;              // a page's avatar,
    uint32_t color = 0;                       // its colour,
    const PageRenderer* renderer = nullptr;   // and its own renderer (eyes, mask); nullptr: one of the core's shapes
    const ui::CustomScene* scene = nullptr;   // a scene's round face (size: its diameter); nullptr: a page's
    float cx = 0, cy = 0, size = 0, rot = 0;  // as it is drawn now: its middle, its size, turned by rot degrees
    // Where it rests, for a place on it that stays as it moves and grows: its middle and its size standing in the
    // middle of the page (a scene's: only these two and rest_cy, its largest size being the scene's to say), raised
    // over a status line, and how far it is raised now (0 .. 1).
    float rest_cx = 0, rest_cy = 0, rest_size = 0;
    float raised_cy = 0, raised_size = 0, raised = 0;
};
// Something the extension puts on the faces. All on the UI task, while it draws or between frames; any may be
// nullptr.
struct Wear {
    void (*next_frame)() = nullptr;  // once before each frame: what it keeps for a frame may be remade from here
    // A number that changes when what is worn looks different (it came or went, or moved); 0: nothing is
    // worn now, and nothing else is asked.
    uint32_t (*look)() = nullptr;
    // What it covers on the screen on this face, for drawing it again; false: nothing on this one.
    bool (*area)(const WornFace& f, lv_area_t* a) = nullptr;
    // Drawn over the face the core has just drawn, in the same strip of the screen.
    void (*draw)(lv_layer_t* layer, const WornFace& f) = nullptr;
    // A page next to the one on screen, while they rest: what a swipe to it will need, made now, one thing a call.
    // True: it made something (no more is made in this tick).
    bool (*ready)(const WornFace& f) = nullptr;
    void (*clear)() = nullptr;  // other pages now: what it kept for the faces goes
};
const Wear* wear();  // nullptr (the default): none

}  // namespace ext
