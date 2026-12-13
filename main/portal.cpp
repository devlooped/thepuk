#include "portal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "board.h"
#include "bots.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "ext.h"
#include "photos.h"
#include "provider.h"
#include "screenlock.h"
#include "settings.h"
#include "settingslock.h"
#include "shapes.h"
#include "src/libs/qrcode/qrcodegen.h"  // LVGL's QR encoder (the sign-in QR on the screen uses it too)

static const char* TAG = "portal";

namespace {

net::Callbacks s_cb{};
httpd_handle_t s_http = nullptr;
uint16_t s_port = 0;

esp_err_t h_index(httpd_req_t* req) {
    net::keep_radio_awake(30);
    ESP_LOGI(TAG, "page for %s", portal::peer_address(req).c_str());
    esp_err_t r = ESP_OK;
    if (ext::portal_index(req, s_cb, &r)) return r;
    httpd_resp_set_status(req, "404 Not Found");
    return httpd_resp_send(req, nullptr, 0);
}

std::string lock_json();  // the screen lock's state (below)
std::string settings_lock_json();
std::string query_value(httpd_req_t* req, const char* key);

// /api/state for a request without the settings lock's session (doc/settings-lock.md): whether the page can ask for
// the PIN here (trusted: an encrypted relay or the setup hotspot), the wait after wrong PINs, and, when guests can
// change the Wi-Fi, what the Wi-Fi part of the page needs (the saved networks' names, never their passwords).
std::string locked_state(httpd_req_t* req) {
    const bool trusted = ext::portal_trusted(req);
    const bool wifi = trusted && settingslock::guest_wifi();
    cJSON* o = cJSON_CreateObject();
    cJSON* lk = cJSON_AddObjectToObject(o, "locked");
    cJSON_AddBoolToObject(lk, "trusted", trusted);
    cJSON_AddNumberToObject(lk, "wait", (settingslock::page_wait_ms() + 999) / 1000);
    cJSON_AddBoolToObject(lk, "wifi", wifi);
    cJSON* n = cJSON_AddObjectToObject(o, "net");
    cJSON_AddStringToObject(n, "device", ext::portal_device_noun());
    cJSON_AddNumberToObject(n, "battery", board::battery_percent());
    cJSON_AddBoolToObject(n, "charging", board::charging());
    if (wifi) {
        s_cb.run_on_app([&] {
            cJSON_AddBoolToObject(n, "connected", net::connected());
            cJSON_AddStringToObject(n, "ssid", net::ssid().c_str());
            cJSON_AddBoolToObject(n, "setup", net::setup_mode());
            cJSON_AddRawToObject(n, "wifi_test", net::wifi_test_json().c_str());
            cJSON* ws = cJSON_AddArrayToObject(o, "wifis");
            for (const auto& w : settings::get().wifis) cJSON_AddItemToArray(ws, cJSON_CreateString(w.ssid.c_str()));
        });
    }
    char* txt = cJSON_PrintUnformatted(o);
    const std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(o);
    return out;
}

esp_err_t h_state(httpd_req_t* req) {
    if (!portal::owner(req)) return portal::send_json(req, locked_state(req));
    std::string out;
    s_cb.run_on_app([&] {
        cJSON* n = cJSON_CreateObject();
        cJSON_AddBoolToObject(n, "connected", net::connected());
        cJSON_AddStringToObject(n, "ip", net::ip().c_str());
        cJSON_AddStringToObject(n, "ssid", net::ssid().c_str());
        cJSON_AddBoolToObject(n, "setup", net::setup_mode());
        cJSON_AddStringToObject(n, "ap", net::ap_ssid().c_str());
        cJSON_AddBoolToObject(n, "time_valid", net::time_valid());
        cJSON_AddRawToObject(n, "wifi_test", net::wifi_test_json().c_str());
        cJSON_AddNumberToObject(n, "battery", board::battery_percent());
        cJSON_AddNumberToObject(n, "battery_mv", board::battery_mv());
        cJSON_AddBoolToObject(n, "charging", board::charging());
        cJSON_AddStringToObject(n, "device", ext::portal_device_noun());
        cJSON_AddBoolToObject(n, "photo_store", photos::can_save());
        // The screen lock (doc/screen-lock.md): whether it's on and when it locks, never the PIN. wait: seconds until
        // the page's PIN is taken again after too many wrong ones (the keypad's count is its own). pending: a PIN set
        // here while it was off, the seconds left to type it on the puck, which turns the lock on.
        cJSON_AddRawToObject(n, "lock", lock_json().c_str());
        cJSON_AddRawToObject(n, "settings_lock", settings_lock_json().c_str());
        char* netjs = cJSON_PrintUnformatted(n);
        cJSON_Delete(n);
        std::string net_str = netjs ? netjs : "{}";
        cJSON_free(netjs);
        if (const std::string net_extra = ext::portal_net_extra_json(); !net_extra.empty() && net_str.size() >= 2) {
            net_str.insert(net_str.size() - 1, (net_str.size() > 2 ? "," : "") + net_extra);
        }
        cJSON* ph = cJSON_CreateObject();  // agentId -> picture key, for bots with a custom picture
        for (const auto& [id, key] : photos::keys()) cJSON_AddStringToObject(ph, id.c_str(), key.c_str());
        char* phjs = cJSON_PrintUnformatted(ph);
        cJSON_Delete(ph);
        std::string extra;  // what each provider and extension adds for its part of the page
        for (provider::Provider* p : provider::all()) {
            const std::string e = p->state_extra_json();
            if (!e.empty()) extra += "," + e;
        }
        if (const std::string e = ext::portal_state_extra_json(); !e.empty()) extra += "," + e;
        if (const std::string i = s_cb.setup_intent ? s_cb.setup_intent() : std::string(); !i.empty())
            extra += ",\"setup_intent\":" + i;
        out = "{\"settings\":" + settings::to_json(false) + ",\"bots\":" + bots::to_json() +
              ",\"photos\":" + (phjs ? phjs : "{}") + ",\"providers\":" + provider::state_json() + extra +
              ",\"net\":" + net_str + "}";
        cJSON_free(phjs);
    });
    return portal::send_json(req, out);
}

// GET /api/photo/<agentId>[?v=key]: the bot's custom picture as a BMP (the page asks with the key, so it can keep
// it for good: a new picture comes with a new key).
esp_err_t h_photo(httpd_req_t* req) {
    std::string id = req->uri + strlen("/api/photo/");
    const size_t q = id.find('?');
    if (q != std::string::npos) id.resize(q);
    const std::string img = photos::bmp(id);
    if (img.empty()) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_send(req, nullptr, 0);
    }
    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=31536000, immutable");
    return httpd_resp_send(req, img.data(), (ssize_t)img.size());
}

// What a guest may send to /api/settings while the settings lock is on and guests can change the Wi-Fi: a network
// to add (wifi_ssid, wifi_pass) that isn't saved yet, and nothing else: not a saved network's password, not forget.
bool guest_wifi_body(const std::string& body, std::string* err) {
    cJSON* o = cJSON_Parse(body.c_str());
    bool ok = cJSON_IsObject(o);
    std::string ssid;
    for (cJSON* c = o ? o->child : nullptr; ok && c; c = c->next) {
        if (!strcmp(c->string, "wifi_ssid") && cJSON_IsString(c)) ssid = c->valuestring;
        else if (strcmp(c->string, "wifi_pass") || !cJSON_IsString(c)) ok = false;
    }
    cJSON_Delete(o);
    if (!ok || ssid.empty()) {
        *err = "Only a Wi-Fi network can be added here.";
        return false;
    }
    bool saved = false;
    s_cb.run_on_app([&] {
        for (const auto& w : settings::get().wifis) saved |= w.ssid == ssid;
    });
    if (saved) *err = "This network is saved already.";
    return !saved;
}

// A settings change that only saves, changes or forgets a Wi-Fi network: the access gate lets those through.
bool wifi_only(const std::string& body) {
    cJSON* o = cJSON_Parse(body.c_str());
    bool only = cJSON_IsObject(o) && o->child;
    for (const cJSON* k = o ? o->child : nullptr; k && only; k = k->next) {
        static const char* keys[] = {"wifi_ssid", "wifi_pass", "wifi_pass_clear", "hotspot", "wifi_forget"};
        only = k->string && std::any_of(std::begin(keys), std::end(keys), [&](const char* w) { return !strcmp(w, k->string); });
    }
    cJSON_Delete(o);
    return only;
}

esp_err_t h_settings(httpd_req_t* req) {
    std::string body;
    if (!portal::read_body(req, body)) return portal::send_error(req, "400 Bad Request", "body");
    if (std::string why; !portal::owner(req) && !guest_wifi_body(body, &why))
        return portal::send_error(req, "403 Forbidden", why.c_str());
    if (esp_err_t r; !wifi_only(body) && portal::refuse_config(req, &r)) return r;
    bool ok = false, added = false, wifi = false, key = false;
    std::string err;
    s_cb.run_on_app([&] {
        ok = settings::apply_json(body.c_str(), &added, &wifi, &key, &err);
        if (ok && s_cb.settings_changed) s_cb.settings_changed(wifi, key);
    });
    if (!ok) return portal::send_error(req, "400 Bad Request", err.c_str());
    // In setup mode a network saved (a new one, or one saved before, changed or not) means setup is done: move to it
    // now, without a restart, as the cable does (the pick after a restart could go back to the network the puck is on),
    // and the hotspot closes once the puck is on it.
    // ?hold=1: the page goes on to another once the puck is on Wi-Fi, and keeps the hotspot until it says so
    // (/api/setup/release). Otherwise the Wi-Fi manager picks up the change live; offline, a network that can't be
    // joined that way restarts the puck, which drops the hotspot.
    std::string ssid;
    if (cJSON* o = cJSON_Parse(body.c_str())) {
        if (const char* v = cJSON_GetStringValue(cJSON_GetObjectItem(o, "wifi_ssid"))) ssid = v;
        cJSON_Delete(o);
    }
    const bool done = (added || !ssid.empty()) && net::setup_mode();
    if (wifi) net::wifi_changed();
    const bool joins = done && !ssid.empty() && net::join_from_setup(ssid, query_value(req, "hold") == "1");
    const bool reboot = done && !joins && !net::connected();
    if (reboot) net::reboot_soon();
    return portal::send_json(req, reboot ? "{\"ok\":true,\"reboot\":true}" : joins ? "{\"ok\":true,\"joins\":true}" : "{\"ok\":true}");
}

// The lock's state as /api/state's net.lock has it, never the PIN.
std::string lock_json() {
    cJSON* lk = cJSON_CreateObject();
    cJSON_AddBoolToObject(lk, "on", screenlock::on());
    cJSON_AddNumberToObject(lk, "after_min", screenlock::after_min());
    cJSON_AddNumberToObject(lk, "wait", (screenlock::page_wait_ms() + 999) / 1000);
    cJSON_AddNumberToObject(lk, "pending", (screenlock::pending_ms() + 999) / 1000);
    char* txt = cJSON_PrintUnformatted(lk);
    const std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(lk);
    return out;
}

// The settings lock's state as /api/state's net.settings_lock has it (doc/settings-lock.md), never the PIN.
std::string settings_lock_json() {
    cJSON* lk = cJSON_CreateObject();
    cJSON_AddBoolToObject(lk, "on", settingslock::on());
    cJSON_AddNumberToObject(lk, "max_volume", settingslock::max_volume());
    cJSON_AddBoolToObject(lk, "guest_wifi", settingslock::guest_wifi());
    cJSON_AddNumberToObject(lk, "pending", (settingslock::pending_ms() + 999) / 1000);
    char* txt = cJSON_PrintUnformatted(lk);
    const std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(lk);
    return out;
}

esp_err_t send_status(httpd_req_t* req, const char* status, cJSON* r) {
    httpd_resp_set_status(req, status);
    char* txt = cJSON_PrintUnformatted(r);
    const std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(r);
    return portal::send_json(req, out);
}

// A value of the request's query (?a=1&s=...), as it is (the page sends only hex and plain words in it).
std::string query_value(httpd_req_t* req, const char* key) {
    const char* q = strchr(req->uri, '?');
    if (!q) return {};
    const size_t klen = strlen(key);
    for (const char* p = q + 1; *p;) {
        const char* end = strchr(p, '&');
        if (!end) end = p + strlen(p);
        if ((size_t)(end - p) > klen && !strncmp(p, key, klen) && p[klen] == '=') return std::string(p + klen + 1, end);
        p = *end ? end + 1 : end;
    }
    return {};
}

// POST /api/unlock {pin}: the settings lock's PIN, for a session (the page sends it as `s` with every request after).
// {end: true}: this session ends (Lock the page). A wrong PIN counts as the page's wrong try (403), and while the
// page's tries wait it's 429 with wait (seconds). Only over an encrypted relay or the setup hotspot (portal_trusted).
esp_err_t h_unlock(httpd_req_t* req) {
    std::string body;
    if (!portal::read_body(req, body, 256)) return portal::send_error(req, "400 Bad Request", "body");
    cJSON* o = cJSON_Parse(body.c_str());
    const char* pv = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "pin"));
    const std::string pin = pv ? pv : "";
    const bool end = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "end"));
    cJSON_Delete(o);
    if (end) {
        settingslock::end_session(query_value(req, "s"));
        return portal::send_json(req, "{\"ok\":true}");
    }
    if (!settingslock::on()) return portal::send_json(req, "{\"ok\":true,\"session\":\"\"}");
    if (!ext::portal_trusted(req)) return portal::refuse(req);
    std::string session;
    const settingslock::Check c = settingslock::unlock(pin, &session);
    cJSON* r = cJSON_CreateObject();
    if (c == settingslock::Check::Ok) {
        cJSON_AddBoolToObject(r, "ok", true);
        cJSON_AddStringToObject(r, "session", session.c_str());
        return send_status(req, "200 OK", r);
    }
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(r, "error", c == settingslock::Check::Wait ? "Too many wrong PINs. Try again in a while."
                                                                         : "That isn't the settings PIN.");
    cJSON_AddNumberToObject(r, "wait", (settingslock::page_wait_ms() + 999) / 1000);
    return send_status(req, c == settingslock::Check::Wait ? "429 Too Many Requests" : "403 Forbidden", r);
}

// POST /api/settingslock {pin?, max_volume?, guest_wifi?, off?}: the settings lock (doc/settings-lock.md). Off, it
// turns on with an 8-digit pin once that PIN is typed on the puck (the answer says confirm); on (with the session, as
// every route then), it changes the PIN or the options, or turns off (off: true).
esp_err_t h_settingslock(httpd_req_t* req) {
    std::string body;
    if (!portal::read_body(req, body, 512)) return portal::send_error(req, "400 Bad Request", "body");
    cJSON* o = cJSON_Parse(body.c_str());
    if (!o) return portal::send_error(req, "400 Bad Request", "invalid JSON");
    const char* pv = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "pin"));
    const std::string pin = pv ? pv : "";
    const bool off = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "off"));
    const cJSON* mv = cJSON_GetObjectItemCaseSensitive(o, "max_volume");
    const cJSON* gw = cJSON_GetObjectItemCaseSensitive(o, "guest_wifi");
    const int max_volume = cJSON_IsNumber(mv) ? (int)mv->valuedouble : settingslock::max_volume();
    const bool guest_wifi = cJSON_IsBool(gw) ? cJSON_IsTrue(gw) != 0 : settingslock::guest_wifi();
    cJSON_Delete(o);
    if (off) {
        settingslock::clear();
        return portal::send_json(req, "{\"ok\":true}");
    }
    std::string err;
    if (!settingslock::set(pin, max_volume, guest_wifi, &err)) return portal::send_error(req, "400 Bad Request", err.c_str());
    return portal::send_json(req, settingslock::pending_ms() ? "{\"ok\":true,\"confirm\":true}" : "{\"ok\":true}");
}

// GET /api/lock: only the lock's state, for the page to follow it. A few bytes, and screenlock is safe from any task,
// so it doesn't wait for the app task or sit behind a whole /api/state on a slow link.
esp_err_t h_lock_state(httpd_req_t* req) { return portal::send_json(req, lock_json()); }

// POST /api/lock {old?, pin?, after_min?, off?}: the screen lock (doc/screen-lock.md). Turns it on with a 4-digit pin
// (once that PIN is typed on the puck: the answer says confirm), changes the pin or Lock after, or turns it off (off:
// true). Once a PIN is set every change needs it as old: a wrong one counts as a wrong try of the page's (403), and
// while the page's tries wait it's 429 with wait (seconds).
esp_err_t h_lock(httpd_req_t* req) {
    std::string body;
    if (!portal::read_body(req, body, 512)) return portal::send_error(req, "400 Bad Request", "body");
    cJSON* o = cJSON_Parse(body.c_str());
    if (!o) return portal::send_error(req, "400 Bad Request", "invalid JSON");
    auto str = [&](const char* k) {
        const char* v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, k));
        return std::string(v ? v : "");
    };
    const std::string old = str("old"), pin = str("pin");
    const bool off = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "off"));
    const cJSON* a = cJSON_GetObjectItemCaseSensitive(o, "after_min");
    const int after = cJSON_IsNumber(a) ? (int)a->valuedouble : screenlock::after_min();
    cJSON_Delete(o);
    int status = 400;
    uint32_t wait = 0;
    std::string err;
    // With the settings lock on, this request got here with its session (Need::Owner): the owner needs no screen
    // lock PIN (doc/settings-lock.md "Both locks").
    const bool owner = settingslock::on();
    const bool ok = off ? screenlock::clear(old, &status, &err, &wait, owner)
                        : screenlock::set(old, pin, after, &status, &err, &wait, owner);
    if (ok) return portal::send_json(req, screenlock::pending_ms() ? "{\"ok\":true,\"confirm\":true}" : "{\"ok\":true}");
    httpd_resp_set_status(req, status == 429 ? "429 Too Many Requests" : status == 403 ? "403 Forbidden" : "400 Bad Request");
    cJSON* r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(r, "error", err.c_str());
    if (wait) cJSON_AddNumberToObject(r, "wait", wait);
    char* txt = cJSON_PrintUnformatted(r);
    const std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(r);
    return portal::send_json(req, out);
}

// POST /api/wifi/test {ssid, pass}: check a network's password by joining it once, before the page saves it. An
// empty pass for a saved network checks the saved one. The outcome shows up in /api/state (net.wifi_test).
esp_err_t h_wifi_test(httpd_req_t* req) {
    std::string body;
    if (!portal::read_body(req, body)) return portal::send_error(req, "400 Bad Request", "body");
    cJSON* o = cJSON_Parse(body.c_str());
    const char* ssid = o ? cJSON_GetStringValue(cJSON_GetObjectItem(o, "ssid")) : nullptr;
    const char* pass = o ? cJSON_GetStringValue(cJSON_GetObjectItem(o, "pass")) : nullptr;
    std::string s = ssid ? ssid : "", p = pass ? pass : "";
    cJSON_Delete(o);
    std::string err;
    if (s.empty() || s.size() > 32)
        return portal::send_error(req, "400 Bad Request", "Wi-Fi network names have 1 to 32 bytes.");
    if (p.empty()) {
        s_cb.run_on_app([&] {
            for (const auto& w : settings::get().wifis)
                if (w.ssid == s) p = w.pass;
        });
    }
    if (!settings::wifi_pass_valid(p, &err)) return portal::send_error(req, "400 Bad Request", err.c_str());
    const bool leaves = net::connected() && !net::setup_mode();
    if (!net::test_wifi(s, p, &err)) return portal::send_error(req, "409 Conflict", err.c_str());
    return portal::send_json(req, leaves ? "{\"ok\":true,\"leaves\":true}" : "{\"ok\":true,\"leaves\":false}");
}

esp_err_t h_bots(httpd_req_t* req) {
    if (esp_err_t r; portal::refuse_config(req, &r)) return r;
    std::string body;
    if (!portal::read_body(req, body)) return portal::send_error(req, "413 Payload Too Large", "roster too large");
    bool ok = false;
    s_cb.run_on_app([&] {
        ok = bots::save_json(body.c_str());
        if (ok && s_cb.bots_changed) s_cb.bots_changed();
    });
    if (!ok) return portal::send_error(req, "400 Bad Request", "invalid roster (need a JSON array of bots)");
    return portal::send_json(req, "{\"ok\":true}");
}

esp_err_t h_avatars(httpd_req_t* req) {
    static const std::string body = shapes::avatars_json();  // static geometry, built once
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, body.data(), body.size());
}

esp_err_t h_scan(httpd_req_t* req) {
    std::string out = net::scan_json();
    if (out.empty()) return portal::send_error(req, "503 Service Unavailable", "scan failed");
    return portal::send_json(req, out);
}

// POST /api/setup/release: the hotspot's page that went on (a network saved with ?hold=1) is done with the hotspot,
// which closes as soon as the puck is on Wi-Fi.
esp_err_t h_setup_release(httpd_req_t* req) {
    net::release_setup();
    return portal::send_json(req, "{\"ok\":true}");
}

esp_err_t h_reboot(httpd_req_t* req) {
    net::reboot_soon();
    return portal::send_json(req, "{\"ok\":true}");
}

std::string uri_tail(httpd_req_t* req, const char* prefix) {
    std::string id = req->uri + strlen(prefix);
    const size_t q = id.find('?');
    if (q != std::string::npos) id.resize(q);
    return id;
}

std::string account_in_uri(httpd_req_t* req, const char* prefix) {
    const std::string id = uri_tail(req, prefix);
    return provider::find(id) || ext::is_extra_account_id(id) ? id : std::string();
}

esp_err_t not_found(httpd_req_t* req) {
    httpd_resp_set_status(req, "404 Not Found");
    return httpd_resp_send(req, nullptr, 0);
}

// /api/account/<provider> (and /api/<provider>, the older path): that provider's account link (state, and
// login | cancel | sync | unlink).
esp_err_t link_state(httpd_req_t* req, const char* provider) {
    std::string out = "{}";
    if (s_cb.link_state) s_cb.run_on_app([&] { out = s_cb.link_state(provider); });
    return portal::send_json(req, out);
}

esp_err_t link_action(httpd_req_t* req, const char* provider) {
    std::string body;
    if (!portal::read_body(req, body)) return portal::send_error(req, "400 Bad Request", "body");
    cJSON* j = cJSON_Parse(body.c_str());
    const char* a = cJSON_GetStringValue(cJSON_GetObjectItem(j, "action"));
    const char* v = cJSON_GetStringValue(cJSON_GetObjectItem(j, "value"));
    std::string action = a ? a : "", value = v ? v : "";
    cJSON_Delete(j);
    if (ext::is_extra_account_id(provider)) value = body;  // its actions have fields of their own
    std::string err;
    if (!ext::is_extra_account_id(provider) && ext::gate_blocks_provider_action(provider, action, &err))
        return portal::send_error(req, "403 Forbidden", err.c_str());
    if (!s_cb.link_action || !s_cb.link_action(provider, action, value, &err))
        return portal::send_error(req, "400 Bad Request", err.empty() ? "unsupported" : err.c_str());
    return link_state(req, provider);
}

// /api/qr/<provider>: that provider's sign-in link as a QR code (SVG). Only the sign-in link, never other text.
esp_err_t h_qr(httpd_req_t* req) {
    const std::string provider = account_in_uri(req, "/api/qr/");
    std::string state = "{}";
    if (s_cb.link_state && !provider.empty()) s_cb.run_on_app([&] { state = s_cb.link_state(provider.c_str()); });
    cJSON* j = cJSON_Parse(state.c_str());
    const char* u = cJSON_GetStringValue(cJSON_GetObjectItem(j, "url"));
    const std::string url = u ? u : "";
    cJSON_Delete(j);
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (url.empty() || url.size() > 200 ||
        !qrcodegen_encodeText(url.c_str(), tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, 10,
                              qrcodegen_Mask_AUTO, true)) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_send(req, nullptr, 0);
    }
    const int n = qrcodegen_getSize(qr), m = n + 8;  // 4 modules of quiet zone around it
    std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " + std::to_string(m) + " " +
                      std::to_string(m) + "\" shape-rendering=\"crispEdges\"><rect width=\"100%\" height=\"100%\" "
                      "fill=\"#fff\"/><path fill=\"#000\" d=\"";
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (qrcodegen_getModule(qr, x, y))
                svg += "M" + std::to_string(x + 4) + " " + std::to_string(y + 4) + "h1v1h-1z";
    svg += "\"/></svg>";
    httpd_resp_set_type(req, "image/svg+xml");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, svg.data(), (ssize_t)svg.size());
}

// /api/bots/<provider>: that assistant's bots, in use or not (its page in the setup portal); POST saves its order
// and hidden bots. /api/state's "bots" and POST /api/bots stay the roster in use.
esp_err_t h_roster_get(httpd_req_t* req) {
    const std::string id = uri_tail(req, "/api/bots/");
    provider::Provider* p = provider::find(id);
    if (!p) return not_found(req);
    std::string out;
    s_cb.run_on_app([&] { out = bots::to_json_for(p->roster_key()); });
    return portal::send_json(req, out);
}

esp_err_t h_roster_post(httpd_req_t* req) {
    const std::string id = uri_tail(req, "/api/bots/");
    provider::Provider* p = provider::find(id);
    if (!p) return not_found(req);
    if (esp_err_t r; portal::refuse_config(req, &r)) return r;
    std::string body;
    if (!portal::read_body(req, body)) return portal::send_error(req, "413 Payload Too Large", "roster too large");
    bool ok = false;
    s_cb.run_on_app([&] {
        ok = bots::save_json_for(p->roster_key(), body.c_str());
        if (ok && s_cb.bots_changed) s_cb.bots_changed();
    });
    if (!ok) return portal::send_error(req, "400 Bad Request", "invalid roster (need a JSON array of bots)");
    return portal::send_json(req, "{\"ok\":true}");
}

esp_err_t h_account_state(httpd_req_t* req) {
    const std::string id = account_in_uri(req, "/api/account/");
    return id.empty() ? not_found(req) : link_state(req, id.c_str());
}

esp_err_t h_account_action(httpd_req_t* req) {
    const std::string id = account_in_uri(req, "/api/account/");
    return id.empty() ? not_found(req) : link_action(req, id.c_str());
}

// /api/<provider>, the older path: the provider is the route's.
esp_err_t h_old_state(httpd_req_t* req) { return link_state(req, (const char*)req->user_ctx); }
esp_err_t h_old_action(httpd_req_t* req) { return link_action(req, (const char*)req->user_ctx); }

// A route and what the settings lock asks of it, and the handler every route goes through.
struct Route {
    const char* uri;
    httpd_method_t method;
    esp_err_t (*fn)(httpd_req_t*);
    portal::Need need;
};

esp_err_t gated(httpd_req_t* req) {
    const Route* r = (const Route*)req->user_ctx;
    if (!portal::allowed(req, r->need)) return portal::refuse(req);
    return r->fn(req);
}

esp_err_t h_old_state_gated(httpd_req_t* req) {
    return portal::allowed(req, portal::Need::Owner) ? h_old_state(req) : portal::refuse(req);
}
esp_err_t h_old_action_gated(httpd_req_t* req) {
    return portal::allowed(req, portal::Need::Owner) ? h_old_action(req) : portal::refuse(req);
}

esp_err_t h_catchall(httpd_req_t* req) {
    // Captive-portal probes (generate_204, hotspot-detect.html, ...) land here.
    ESP_LOGI(TAG, "redirect %s for %s", req->uri, portal::peer_address(req).c_str());
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", net::setup_mode() ? "http://192.168.4.1/" : "/");
    return httpd_resp_send(req, nullptr, 0);
}

}  // namespace

namespace portal {

bool owner(httpd_req_t* req) {
    if (!settingslock::on()) return true;
    return ext::portal_trusted(req) && settingslock::session_ok(query_value(req, "s"));
}

bool allowed(httpd_req_t* req, Need need) {
    if (need == Need::Open || owner(req)) return true;
    return need == Need::Wifi && settingslock::guest_wifi() && ext::portal_trusted(req);
}

esp_err_t refuse(httpd_req_t* req) {
    ESP_LOGI(TAG, "settings lock: %s refused", req->uri);
    httpd_resp_set_status(req, "403 Forbidden");
    return send_json(req, "{\"ok\":false,\"locked\":true,\"error\":\"This puk is locked by its owner.\"}");
}

esp_err_t send_json(httpd_req_t* req, const std::string& body) {
    net::keep_radio_awake(30);  // the setup page is in use: full speed while it polls
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body.data(), body.size());
}

esp_err_t send_error(httpd_req_t* req, const char* status, const char* msg) {
    httpd_resp_set_status(req, status);
    std::string b = std::string("{\"ok\":false,\"error\":\"") + msg + "\"}";
    return send_json(req, b);
}

bool refuse_config(httpd_req_t* req, esp_err_t* result) {
    std::string err;
    if (!ext::gate_blocks_config(&err)) return false;
    *result = send_error(req, "403 Forbidden", err.c_str());
    return true;
}

bool read_body(httpd_req_t* req, std::string& out, size_t max) {
    if (req->content_len > max) return false;
    out.resize(req->content_len);
    size_t got = 0;
    int timeouts = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, out.data() + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

bool header_has(httpd_req_t* req, const char* field, const char* token) {
    char v[256];
    const esp_err_t e = httpd_req_get_hdr_value_str(req, field, v, sizeof(v));
    if (e != ESP_OK && e != ESP_ERR_HTTPD_RESULT_TRUNC) return false;
    for (char* c = v; *c; c++) *c = (char)tolower((unsigned char)*c);
    std::string t(token);
    for (char& c : t) c = (char)tolower((unsigned char)c);
    return strstr(v, t.c_str()) != nullptr;
}

const std::string& page_sha256() {
    static const std::string hex = ext::portal_page_sha256();
    return hex;
}

uint16_t port() { return s_port; }

void start(const net::Callbacks& cb, uint16_t port) {
    if (s_http) return;
    s_cb = cb;
    s_port = port;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = port;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = (uint16_t)(23 + ext::portal_extra_route_count() + 2 * provider::all().size());
    cfg.stack_size = 8192;
    cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 5;
    if (httpd_start(&s_http, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed (port %u)", (unsigned)port);
        return;
    }
    // Each route with what the settings lock asks of it (portal::Need); the older per-provider paths below are Owner's.
    static const Route routes[] = {
        {"/", HTTP_GET, h_index, portal::Need::Open},
        {"/api/state", HTTP_GET, h_state, portal::Need::Open},  // a short one without the session (locked_state)
        {"/api/unlock", HTTP_POST, h_unlock, portal::Need::Open},
        {"/api/settingslock", HTTP_POST, h_settingslock, portal::Need::Owner},
        {"/api/settings", HTTP_POST, h_settings, portal::Need::Wifi},  // a guest only adds a network (guest_wifi_body)
        {"/api/lock", HTTP_POST, h_lock, portal::Need::Owner},
        {"/api/lock", HTTP_GET, h_lock_state, portal::Need::Owner},
        {"/api/bots", HTTP_POST, h_bots, portal::Need::Owner},
        {"/api/bots/*", HTTP_GET, h_roster_get, portal::Need::Owner},
        {"/api/bots/*", HTTP_POST, h_roster_post, portal::Need::Owner},
        {"/api/scan", HTTP_GET, h_scan, portal::Need::Wifi},
        {"/api/wifi/test", HTTP_POST, h_wifi_test, portal::Need::Wifi},
        {"/api/setup/release", HTTP_POST, h_setup_release, portal::Need::Wifi},
        {"/api/avatars", HTTP_GET, h_avatars, portal::Need::Open},  // the shapes' geometry, the same on every puck
        {"/api/photo/*", HTTP_GET, h_photo, portal::Need::Owner},
        {"/api/reboot", HTTP_POST, h_reboot, portal::Need::Owner},
        {"/api/account/*", HTTP_GET, h_account_state, portal::Need::Owner},
        {"/api/account/*", HTTP_POST, h_account_action, portal::Need::Owner},
        {"/api/qr/*", HTTP_GET, h_qr, portal::Need::Owner},
    };
    for (const Route& r : routes) {
        httpd_uri_t u{};
        u.uri = r.uri;
        u.method = r.method;
        u.handler = gated;
        u.user_ctx = (void*)&r;
        httpd_register_uri_handler(s_http, &u);
    }
    ext::portal_register_routes(s_http, s_cb);
    // The older per-provider paths, for each provider in the build. The strings live as long as the server.
    static std::vector<std::string> s_old_uris;
    s_old_uris.clear();
    for (provider::Provider* p : provider::all()) s_old_uris.push_back(std::string("/api/") + p->id());
    for (size_t i = 0; i < s_old_uris.size(); i++) {
        for (httpd_method_t m : {HTTP_GET, HTTP_POST}) {
            httpd_uri_t u{};
            u.uri = s_old_uris[i].c_str();
            u.method = m;
            u.handler = m == HTTP_GET ? h_old_state_gated : h_old_action_gated;
            u.user_ctx = (void*)provider::all()[i]->id();
            httpd_register_uri_handler(s_http, &u);
        }
    }
    httpd_uri_t catchall{};  // last: captive-portal probes and anything else
    catchall.uri = "/*";
    catchall.method = HTTP_GET;
    catchall.handler = h_catchall;
    httpd_register_uri_handler(s_http, &catchall);
}

}  // namespace portal
