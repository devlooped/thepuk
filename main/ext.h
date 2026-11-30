#pragma once

// Optional extension hooks for projects that embed this firmware.
// Standalone builds link ext_default.cpp (no-op defaults).

#include <stddef.h>
#include <stdint.h>
#include <string>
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
bool full_swipe_repaint();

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

// ---- Input & audio hooks ----
bool touch_override(int32_t* x, int32_t* y, bool* pressed);
struct SocketTuning {
    int core = -1;
    int connect_priority = 4;
    bool resume_tls = true;
};
SocketTuning socket_tuning();
void on_speaker_underrun();
void on_speaker_frame(const int16_t* pcm, size_t samples, bool active);
void on_mic_frame(int16_t* mic, int16_t* ref, size_t samples, float makeup, bool speaker_active);

// ---- Optional assistant access gate ----
bool gate_enabled();
bool gate_signed_in();
bool gate_allows(const char* provider_id);
std::string gate_account_name();
std::string gate_idle_hint();
void gate_show_locked(provider::Provider& p);
void gate_on_action();
void gate_tick(bool idle, bool call_open, bool net_connected);
const char* gate_setting_title();
const char* gate_setting_button();
bool gate_blocks_provider_action(const char* provider_id, const std::string& action, std::string* err);
bool is_extra_account_id(const std::string& id);
bool handle_extra_account_state(const char* id, std::string* out);
bool handle_extra_account_action(const char* id, const std::string& action, const std::string& value, std::string* err);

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
};

const PageRenderer* custom_page_renderer();
bool custom_shape_from_str(const char* s, Shape* out);
const char* custom_shape_to_str(Shape s);

}  // namespace ext
