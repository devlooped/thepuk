#include "settings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "ext.h"
#include "net.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "provider.h"
#include "sdkconfig.h"
#include "secret.h"
#include "photos.h"

static const char* TAG = "settings";

// The settings namespace. It was "grokpuk" until the product became thepuk. A puck that still has the old one copies
// it to the new one when it starts (copy_old_namespace). If the copy can't finish, this run keeps using the old
// namespace: never half the settings.
static const char* const NS_NEW = "thepuk";
static const char* const NS_OLD = "grokpuk";
static const char* NS = NS_NEW;

namespace {
Settings s_settings;

// Every entry of NS_OLD into NS_NEW (the three types the firmware stores; anything else is reported and left behind).
// True when NS_NEW holds all of it, or there was nothing to copy.
bool copy_old_namespace() {
    struct Item {
        std::string key;
        nvs_type_t type;
    };
    std::vector<Item> items;
    nvs_iterator_t it = nullptr;
    for (esp_err_t r = nvs_entry_find(NVS_DEFAULT_PART_NAME, NS_OLD, NVS_TYPE_ANY, &it); r == ESP_OK;
         r = nvs_entry_next(&it)) {
        nvs_entry_info_t info;
        if (nvs_entry_info(it, &info) == ESP_OK) items.push_back({info.key, info.type});
    }
    nvs_release_iterator(it);

    if (items.empty()) return true;
    nvs_handle_t to, from;
    if (nvs_open(NS_NEW, NVS_READWRITE, &to) != ESP_OK) return false;
    bool ok = true;
    int copied = 0;
    if (nvs_open(NS_OLD, NVS_READONLY, &from) == ESP_OK) {
        for (const Item& i : items) {
            const char* k = i.key.c_str();
            esp_err_t e = ESP_ERR_NOT_SUPPORTED;
            if (i.type == NVS_TYPE_STR || i.type == NVS_TYPE_BLOB) {
                const bool str = i.type == NVS_TYPE_STR;
                size_t len = 0;
                e = str ? nvs_get_str(from, k, nullptr, &len) : nvs_get_blob(from, k, nullptr, &len);
                std::string v(len, '\0');
                if (e == ESP_OK) e = str ? nvs_get_str(from, k, v.data(), &len) : nvs_get_blob(from, k, v.data(), &len);
                if (e == ESP_OK) e = str ? nvs_set_str(to, k, v.c_str()) : nvs_set_blob(to, k, v.data(), len);
            } else if (i.type == NVS_TYPE_I32) {
                int32_t v = 0;
                e = nvs_get_i32(from, k, &v);
                if (e == ESP_OK) e = nvs_set_i32(to, k, v);
            }
            if (e == ESP_OK) {
                copied++;
            } else {
                ok = false;
                ESP_LOGE(TAG, "copying setting %s from \"%s\": %s", k, NS_OLD, esp_err_to_name(e));
            }
        }
        nvs_close(from);
    } else {
        ok = false;
    }
    if (nvs_commit(to) != ESP_OK) ok = false;
    nvs_close(to);
    ESP_LOGW(TAG, "copied %d of %d from \"%s\" to \"%s\"%s", copied, (int)items.size(), NS_OLD, NS_NEW,
             ok ? "" : "; keeping the old ones for now");
    return ok;
}
}  // namespace

namespace settings {
void forget_old_namespace() {
    if (NS != NS_NEW) return;  // still running on the old one (the copy didn't finish)
    nvs_iterator_t it = nullptr;
    const bool any = nvs_entry_find(NVS_DEFAULT_PART_NAME, NS_OLD, NVS_TYPE_ANY, &it) == ESP_OK;
    nvs_release_iterator(it);
    if (!any) return;
    nvs_handle_t h;
    if (nvs_open(NS_OLD, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK) ESP_LOGI(TAG, "the old \"%s\" copy is gone", NS_OLD);
    nvs_close(h);
}
}  // namespace settings

namespace {

std::string get_str(nvs_handle_t h, const char* key, const std::string& def) {
    size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len == 0) return def;
    std::string v(len, '\0');
    nvs_get_str(h, key, v.data(), &len);
    v.resize(len - 1);
    return v;
}

// Secrets at rest (main/secret.h). The core's own are stored sealed: the xAI key ("key"), the Wi-Fi passwords (the
// old single network's "pass", and each "p" in "wifis"), and the blobs in SECRET_BLOBS (plus extension secret blobs),
// which load_blob() and save_blob() open and seal for whoever keeps them. A provider seals its own sign-in itself.
const char* const SECRET_BLOBS[] = {
    "appw",  // the setup hotspot's password (setup_password)
};

bool secret_blob(const char* key) {
    for (const char* k : SECRET_BLOBS)
        if (strcmp(k, key) == 0) return true;
    return ext::is_extra_secret_blob(key);
}

// Each secret's stored form as last read or written, by its plain value: save() writes every setting, and a fresh
// seal (a new nonce) of an unchanged password would rewrite it in flash at every volume change. With the same bytes
// NVS leaves it alone.
std::mutex s_seal_mu;
std::map<std::string, std::string> s_sealed_as;

std::string seal_kept(const std::string& plain) {
    if (plain.empty() || !secret::ready()) return plain;
    std::lock_guard<std::mutex> lk(s_seal_mu);
    auto it = s_sealed_as.find(plain);
    if (it != s_sealed_as.end()) return it->second;
    std::string stored = secret::seal(plain);
    if (secret::sealed(stored)) s_sealed_as[plain] = stored;
    return stored;
}

// False when it is sealed and can't be opened here (another puck's, or damaged): then it's as if it weren't set,
// and signing in or typing it again replaces it.
bool open_kept(const char* what, const std::string& stored, std::string* plain) {
    if (!secret::open(stored, plain)) {
        ESP_LOGW(TAG, "%s can't be opened on this puck: as if it weren't set", what);
        return false;
    }
    if (secret::sealed(stored)) {
        std::lock_guard<std::mutex> lk(s_seal_mu);
        s_sealed_as[*plain] = stored;
    }
    return true;
}

std::string get_secret(nvs_handle_t h, const char* key, const std::string& def) {
    const std::string stored = get_str(h, key, "");
    std::string v;
    return !stored.empty() && open_kept(key, stored, &v) ? v : def;
}

const char* jstr(cJSON* o, const char* k);

// Rewrites, sealed, each secret an older firmware stored plain. One value at a time, each committed on its own: a
// power cut in between leaves some sealed and some plain, and both read back (secret::open).
void seal_plain_secrets(const char* ns) {
    if (!secret::ready()) return;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return;
    int n = 0;
    auto done = [&](esp_err_t e) {
        if (e == ESP_OK) e = nvs_commit(h);
        if (e == ESP_OK) n++;
    };
    for (const char* k : {"key", "pass"}) {
        const std::string v = get_str(h, k, "");
        if (!v.empty() && !secret::sealed(v)) done(nvs_set_str(h, k, seal_kept(v).c_str()));
    }
    auto get_blob = [&](const char* k) {
        size_t len = 0;
        std::string v;
        if (nvs_get_blob(h, k, nullptr, &len) == ESP_OK && len) {
            v.resize(len);
            if (nvs_get_blob(h, k, v.data(), &len) != ESP_OK) v.clear();
        }
        return v;
    };
    // The saved networks: only their passwords, in place (the list itself is load_wifis' to read).
    if (const std::string blob = get_blob("wifis"); !blob.empty()) {
        cJSON* arr = cJSON_ParseWithLength(blob.data(), blob.size());
        bool changed = false;
        cJSON* it;
        cJSON_ArrayForEach(it, arr) {
            const char* p = jstr(it, "p");
            if (p && *p && !secret::sealed(p)) {
                cJSON_ReplaceItemInObject(it, "p", cJSON_CreateString(seal_kept(p).c_str()));
                changed = true;
            }
        }
        if (changed) {
            char* txt = cJSON_PrintUnformatted(arr);
            if (txt) done(nvs_set_blob(h, "wifis", txt, strlen(txt)));
            cJSON_free(txt);
        }
        cJSON_Delete(arr);
    }
    for (const char* k : SECRET_BLOBS) {
        const std::string v = get_blob(k);
        if (!v.empty() && !secret::sealed(v)) {
            const std::string s = seal_kept(v);
            done(nvs_set_blob(h, k, s.data(), s.size()));
        }
    }
    nvs_close(h);
    if (n) ESP_LOGI(TAG, "sealed %d secret%s an older firmware stored as they were", n, n == 1 ? "" : "s");
}

int get_int(nvs_handle_t h, const char* key, int def) {
    int32_t v;
    return nvs_get_i32(h, key, &v) == ESP_OK ? v : def;
}

const char* jstr(cJSON* o, const char* k) {
    cJSON* i = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(i) ? i->valuestring : nullptr;
}

bool jnum(cJSON* o, const char* k, double* out) {
    cJSON* i = cJSON_GetObjectItem(o, k);
    if (!cJSON_IsNumber(i)) return false;
    *out = i->valuedouble;
    return true;
}

// Saved networks live in one JSON blob: [{"s":ssid,"p":pass,"h":hotspot,"pp":previous pass}], each pass sealed
// (secret.h).
void load_wifis(Settings& s, const std::string& blob) {
    cJSON* arr = cJSON_ParseWithLength(blob.data(), blob.size());
    cJSON* it;
    cJSON_ArrayForEach(it, arr) {
        const char* ssid = jstr(it, "s");
        if (!ssid || !*ssid || s.wifis.size() >= settings::MAX_WIFIS) continue;
        const char* stored = jstr(it, "p");
        std::string pass;
        if (stored && !open_kept("a Wi-Fi password", stored, &pass)) pass.clear();
        s.wifis.push_back({ssid, pass, cJSON_IsTrue(cJSON_GetObjectItem(it, "h")) != 0});
        if (const char* prev = jstr(it, "pp"); prev && !open_kept("a Wi-Fi password", prev, &s.wifis.back().prev))
            s.wifis.back().prev.clear();
    }
    cJSON_Delete(arr);
}

std::string wifis_blob(const Settings& s) {
    cJSON* arr = cJSON_CreateArray();
    for (const auto& w : s.wifis) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "s", w.ssid.c_str());
        cJSON_AddStringToObject(o, "p", seal_kept(w.pass).c_str());
        if (w.hotspot) cJSON_AddTrueToObject(o, "h");
        if (!w.prev.empty()) cJSON_AddStringToObject(o, "pp", seal_kept(w.prev).c_str());
        cJSON_AddItemToArray(arr, o);
    }
    char* txt = cJSON_PrintUnformatted(arr);
    std::string out = txt ? txt : "[]";
    cJSON_free(txt);
    cJSON_Delete(arr);
    return out;
}

WifiNet* find_wifi(Settings& s, const std::string& ssid) {
    for (auto& w : s.wifis)
        if (w.ssid == ssid) return &w;
    return nullptr;
}
}  // namespace

namespace settings {

void factory_reset() {
    ESP_LOGW(TAG, "factory reset: the settings and the pictures are erased, then a restart");
    photos::erase();
    nvs_flash_erase();  // de-initializes NVS first: nothing written from here on is kept
    net::reboot_soon();
}

void init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    secret::init();  // before anything reads a secret (on the puck's first boot with it, burns its key: secret.cpp)
    if (!copy_old_namespace()) NS = NS_OLD;  // see NS_NEW: never half the settings
    ext::on_settings_loaded();
    seal_plain_secrets(NS);
    Settings& s = s_settings;
    std::string legacy_ssid = CONFIG_THEPUK_DEFAULT_WIFI_SSID, legacy_pass = CONFIG_THEPUK_DEFAULT_WIFI_PASS;
    s.api_key = CONFIG_THEPUK_DEFAULT_XAI_KEY;

    int seen = -1;  // no "seen" yet: a new puck, or one from before it
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        legacy_ssid = get_str(h, "ssid", legacy_ssid);
        legacy_pass = get_secret(h, "pass", legacy_pass);
        s.api_key = get_secret(h, "key", s.api_key);
        s.tz = get_str(h, "tz", s.tz);
        s.volume = std::clamp(get_int(h, "vol", s.volume), ui::LEVEL_MIN, 100);
        s.brightness = std::clamp(get_int(h, "bright", s.brightness), ui::LEVEL_MIN, 100);
        s.text_size = std::clamp(get_int(h, "textsz", s.text_size), 0, 2);
        s.mic_gain = get_int(h, "micgain", s.mic_gain);
        s.speed = get_int(h, "speed", (int)(s.speed * 100)) / 100.0f;
        s.show_words = get_int(h, "words", s.show_words ? 1 : 0) != 0;
        s.talk_over = get_int(h, "talkover", s.talk_over ? 1 : 0) != 0;
        s.call_buttons = get_int(h, "callbtns", s.call_buttons ? 1 : 0) != 0;
        s.sounds = get_int(h, "sounds", s.sounds ? 1 : 0) != 0;
        s.alive = get_int(h, "alive", s.alive ? 1 : 0) != 0;
        s.alive_sounds = get_int(h, "alivesnd", s.alive_sounds ? 1 : 0) != 0;
        s.light_sleep_min = get_int(h, "lsleep", s.light_sleep_min);
        s.deep_sleep_min = get_int(h, "dsleep", s.deep_sleep_min);
        s.provider = get_str(h, "provider", "");
        seen = get_int(h, "seen", -1);
        nvs_close(h);
    }
    const std::string blob = load_blob("wifis");
    if (!blob.empty()) load_wifis(s, blob);
    else if (!legacy_ssid.empty()) s.wifis.push_back({legacy_ssid, legacy_pass, false});  // single-network firmware
    // A puck from before there was a choice has none stored: the build's default, by its id like any other.
    if (s.provider.empty()) s.provider = provider::fallback().id();
    s.seen = seen < 0 ? 0 : (uint32_t)seen;
    // A puck set up before there was anything to see once: its first Wi-Fi and its first bot are long past.
    if (seen < 0 && !s.wifis.empty()) s.seen |= SEEN_FIRST_WIFI | SEEN_TUTORIAL;
}

Settings& get() { return s_settings; }

const char* iana_tz() {
    // The presets the setup page used to offer -> one IANA zone with the same rules (a fallback for typed messages
    // until the Grok Bot account's zone is known).
    static const struct {
        const char* posix;
        const char* iana;
    } MAP[] = {
        {"GMT0BST,M3.5.0/1,M10.5.0", "Europe/London"},      {"CET-1CEST,M3.5.0,M10.5.0/3", "Europe/Madrid"},
        {"EET-2EEST,M3.5.0/3,M10.5.0/4", "Europe/Athens"},  {"<+03>-3", "Europe/Istanbul"},
        {"<+04>-4", "Asia/Dubai"},                          {"IST-5:30", "Asia/Kolkata"},
        {"<+07>-7", "Asia/Bangkok"},                        {"<+08>-8", "Asia/Singapore"},
        {"HKT-8", "Asia/Hong_Kong"},                        {"CST-8", "Asia/Shanghai"},
        {"JST-9", "Asia/Tokyo"},                            {"AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia/Sydney"},
        {"NZST-12NZDT,M9.5.0,M4.1.0/3", "Pacific/Auckland"}, {"EST5EDT,M3.2.0,M11.1.0", "America/New_York"},
        {"CST6CDT,M3.2.0,M11.1.0", "America/Chicago"},      {"MST7MDT,M3.2.0,M11.1.0", "America/Denver"},
        {"MST7", "America/Phoenix"},                        {"PST8PDT,M3.2.0,M11.1.0", "America/Los_Angeles"},
        {"CST6", "America/Mexico_City"},                    {"<-03>3", "America/Sao_Paulo"},
    };
    for (const auto& m : MAP)
        if (s_settings.tz == m.posix) return m.iana;
    return "";
}

void save() {
    ext::on_settings_saved();
    const Settings& s = s_settings;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, "ssid");  // replaced by the "wifis" list
    nvs_erase_key(h, "pass");
    const std::string wifis = wifis_blob(s);
    nvs_set_blob(h, "wifis", wifis.data(), wifis.size());
    nvs_set_str(h, "key", seal_kept(s.api_key).c_str());
    nvs_set_str(h, "tz", s.tz.c_str());
    nvs_set_i32(h, "vol", s.volume);
    nvs_set_i32(h, "bright", s.brightness);
    nvs_set_i32(h, "textsz", s.text_size);
    nvs_set_i32(h, "micgain", s.mic_gain);
    nvs_set_i32(h, "speed", (int32_t)(s.speed * 100 + 0.5f));
    nvs_set_i32(h, "words", s.show_words ? 1 : 0);
    nvs_set_i32(h, "talkover", s.talk_over ? 1 : 0);
    nvs_set_i32(h, "callbtns", s.call_buttons ? 1 : 0);
    nvs_set_i32(h, "sounds", s.sounds ? 1 : 0);
    nvs_set_i32(h, "alive", s.alive ? 1 : 0);
    nvs_set_i32(h, "alivesnd", s.alive_sounds ? 1 : 0);
    nvs_set_i32(h, "lsleep", s.light_sleep_min);
    nvs_set_i32(h, "dsleep", s.deep_sleep_min);
    nvs_set_str(h, "provider", s.provider.c_str());
    nvs_set_i32(h, "seen", (int32_t)s.seen);
    nvs_commit(h);
    nvs_close(h);
}

std::string to_json(bool include_secrets) {
    const Settings& s = s_settings;
    cJSON* o = cJSON_CreateObject();
    cJSON* wifis = cJSON_AddArrayToObject(o, "wifis");
    for (const auto& w : s.wifis) {
        cJSON* n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "ssid", w.ssid.c_str());
        cJSON_AddBoolToObject(n, "pass_set", !w.pass.empty());
        cJSON_AddBoolToObject(n, "hotspot", w.hotspot);
        if (include_secrets) cJSON_AddStringToObject(n, "pass", w.pass.c_str());
        cJSON_AddItemToArray(wifis, n);
    }
    cJSON_AddBoolToObject(o, "api_key_set", !s.api_key.empty());
    if (include_secrets) {
        cJSON_AddStringToObject(o, "api_key", s.api_key.c_str());
    } else if (s.api_key.size() > 8) {
        std::string hint = s.api_key.substr(0, 4) + "…" + s.api_key.substr(s.api_key.size() - 4);
        cJSON_AddStringToObject(o, "api_key_hint", hint.c_str());
    }
    cJSON_AddStringToObject(o, "tz", s.tz.c_str());
    cJSON_AddNumberToObject(o, "volume", s.volume);
    cJSON_AddNumberToObject(o, "brightness", s.brightness);
    static const char* const TEXT_SIZES[3] = {"smaller", "normal", "larger"};
    cJSON_AddStringToObject(o, "text_size", TEXT_SIZES[std::clamp(s.text_size, 0, 2)]);
    cJSON_AddNumberToObject(o, "mic_gain", s.mic_gain);
    cJSON_AddNumberToObject(o, "speed", s.speed);
    cJSON_AddBoolToObject(o, "show_words", s.show_words);
    cJSON_AddBoolToObject(o, "talk_over", s.talk_over);
    cJSON_AddBoolToObject(o, "call_buttons", s.call_buttons);
    cJSON_AddBoolToObject(o, "sounds", s.sounds);
    cJSON_AddBoolToObject(o, "alive", s.alive);
    cJSON_AddBoolToObject(o, "alive_sounds", s.alive_sounds);
    if (!ext::alive_allowed()) cJSON_AddBoolToObject(o, "alive_off", true);  // the setup page leaves them out
    cJSON_AddNumberToObject(o, "light_sleep_min", s.light_sleep_min);
    cJSON_AddNumberToObject(o, "deep_sleep_min", s.deep_sleep_min);
    cJSON_AddStringToObject(o, "provider", provider::active().id());
    // Each provider's own settings, under the names it declares (provider::Field).
    for (provider::Provider* p : provider::all()) {
        for (const provider::Field& f : p->fields()) {
            if (cJSON_HasObjectItem(o, f.key.c_str())) continue;
            if (f.type == "secret") {  // write-only: only whether one is saved
                cJSON_AddStringToObject(o, f.key.c_str(), "");
                cJSON_AddBoolToObject(o, (f.key + "_set").c_str(), !p->setting(f.key).empty());
            } else {
                cJSON_AddStringToObject(o, f.key.c_str(), p->setting(f.key).c_str());
            }
        }
    }
    char* txt = cJSON_PrintUnformatted(o);
    std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(o);
    return out;
}

bool wifi_pass_valid(const std::string& p, std::string* err) {
    if (p.empty()) return true;
    if (p.size() == 64 && std::all_of(p.begin(), p.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }))
        return true;
    if (!std::all_of(p.begin(), p.end(), [](char c) { return c >= 0x20 && c <= 0x7e; })) {
        if (err) *err = "The puk can only use Wi-Fi passwords made of plain letters, digits, spaces and symbols (no accents or emoji).";
        return false;
    }
    if (p.size() < 8 || p.size() > 63) {
        if (err) *err = "Wi-Fi passwords have 8 to 63 characters.";
        return false;
    }
    return true;
}

bool apply_json(const char* json, bool* wifi_added, bool* wifi_changed, bool* key_changed, std::string* err) {
    cJSON* o = cJSON_Parse(json);
    if (!o) {
        if (err) *err = "invalid JSON";
        return false;
    }
    Settings& s = s_settings;
    *wifi_added = *wifi_changed = *key_changed = false;
    const char* v;
    double d;
    // Add or update a network: {wifi_ssid, wifi_pass?, wifi_pass_clear?, hotspot?}.
    // An empty password keeps the saved one, so this also just flips the hotspot flag.
    if ((v = jstr(o, "wifi_ssid")) && *v) {
        if (strlen(v) > 32) {
            if (err) *err = "Wi-Fi network names have at most 32 bytes.";
            cJSON_Delete(o);
            return false;
        }
        if (const char* p = jstr(o, "wifi_pass"); p && !wifi_pass_valid(p, err)) {
            cJSON_Delete(o);
            return false;
        }
        WifiNet* w = find_wifi(s, v);
        if (!w) {
            if (s.wifis.size() >= MAX_WIFIS) {
                if (err) *err = "You can save up to 5 networks. Forget one first.";
                cJSON_Delete(o);
                return false;
            }
            s.wifis.push_back({v, "", false});
            w = &s.wifis.back();
            *wifi_added = true;
        }
        // A password that changes leaves the one it replaces as the previous one, until the new one joins
        // (wifi_joined); the one before that stays when the last change never joined.
        auto replace = [&](const std::string& now) {
            if (w->prev.empty()) w->prev = w->pass;
            if (w->prev == now) w->prev.clear();
            w->pass = now;
            *wifi_added = true;
        };
        const char* p = jstr(o, "wifi_pass");
        if (p && *p && w->pass != p) replace(p);
        if (cJSON_IsTrue(cJSON_GetObjectItem(o, "wifi_pass_clear")) && !w->pass.empty()) replace("");
        cJSON* hs = cJSON_GetObjectItem(o, "hotspot");
        if (cJSON_IsBool(hs) && w->hotspot != (bool)cJSON_IsTrue(hs)) {
            w->hotspot = cJSON_IsTrue(hs) != 0;
            *wifi_changed = true;
        }
    }
    if ((v = jstr(o, "wifi_forget"))) {
        auto it = std::find_if(s.wifis.begin(), s.wifis.end(), [&](const WifiNet& w) { return w.ssid == v; });
        if (it != s.wifis.end()) {
            s.wifis.erase(it);
            *wifi_changed = true;
        }
    }
    if (*wifi_added) *wifi_changed = true;
    if ((v = jstr(o, "api_key")) && *v && s.api_key != v) {
        s.api_key = v;
        *key_changed = true;
    }
    if ((v = jstr(o, "tz")) && *v) s.tz = v;
    if (jnum(o, "volume", &d)) s.volume = std::clamp((int)d, ui::LEVEL_MIN, 100);
    if (jnum(o, "brightness", &d)) s.brightness = std::clamp((int)d, ui::LEVEL_MIN, 100);
    if ((v = jstr(o, "text_size"))) {
        if (std::strcmp(v, "smaller") == 0) s.text_size = 0;
        else if (std::strcmp(v, "normal") == 0) s.text_size = 1;
        else if (std::strcmp(v, "larger") == 0) s.text_size = 2;
    } else if (jnum(o, "text_size", &d)) {
        s.text_size = std::clamp((int)d, 0, 2);
    }
    if (jnum(o, "mic_gain", &d)) s.mic_gain = std::clamp((int)d, 0, 42);
    if (jnum(o, "speed", &d)) s.speed = std::clamp((float)d, 0.7f, 1.5f);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "show_words"); cJSON_IsBool(b))
        s.show_words = cJSON_IsTrue(b);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "talk_over"); cJSON_IsBool(b))
        s.talk_over = cJSON_IsTrue(b);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "call_buttons"); cJSON_IsBool(b))
        s.call_buttons = cJSON_IsTrue(b);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "sounds"); cJSON_IsBool(b)) s.sounds = cJSON_IsTrue(b);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "alive"); cJSON_IsBool(b)) s.alive = cJSON_IsTrue(b);
    if (const cJSON* b = cJSON_GetObjectItemCaseSensitive(o, "alive_sounds"); cJSON_IsBool(b))
        s.alive_sounds = cJSON_IsTrue(b);
    if (jnum(o, "light_sleep_min", &d)) s.light_sleep_min = std::clamp((int)d, 0, 24 * 60);
    if (jnum(o, "deep_sleep_min", &d)) s.deep_sleep_min = std::clamp((int)d, 0, 24 * 60);
    if ((v = jstr(o, "provider"))) {  // a provider in this build
        if (const provider::Provider* p = provider::find(v)) s.provider = p->id();
    }
    // Each provider's own settings: it checks and stores them itself.
    for (provider::Provider* p : provider::all())
        for (const provider::Field& f : p->fields())
            if ((v = jstr(o, f.key.c_str())) && (f.type != "secret" || *v)) p->apply_setting(f.key, v);
    cJSON_Delete(o);
    save();
    ESP_LOGI(TAG, "settings saved");
    return true;
}

bool wifi_joined(const std::string& ssid, const std::string& pass) {
    WifiNet* w = find_wifi(s_settings, ssid);
    if (!w || w->prev.empty() || w->pass != pass) return false;
    w->prev.clear();
    save();
    return true;
}

std::string setup_password() {
    static std::mutex mu;
    static std::string pw;
    std::lock_guard<std::mutex> lk(mu);
    if (!pw.empty()) return pw;
    const std::string fixed = CONFIG_THEPUK_AP_PASSWORD;
    if (!fixed.empty()) return fixed.size() >= 8 ? (pw = fixed) : std::string();
    pw = load_blob("appw");
    if (pw.size() >= 8) return pw;
    // Lowercase letters and digits without look-alikes (0/o, 1/l/i): easy to type on a phone if it can't scan.
    static const char ALPHA[] = "abcdefghjkmnpqrstuvwxyz23456789";
    uint8_t r[10];
    esp_fill_random(r, sizeof(r));
    pw.clear();
    for (uint8_t b : r) pw += ALPHA[b % (sizeof(ALPHA) - 1)];
    save_blob("appw", pw);
    return pw;
}

namespace {
std::mutex s_val_mu;
std::map<std::string, std::string> s_vals;  // key -> value, as read from NVS or set
std::map<std::string, bool> s_val_set;      // key -> present (in NVS, or set this run); absent = the default
}  // namespace

std::string value(const char* key, const char* def) {
    std::lock_guard<std::mutex> lk(s_val_mu);
    auto it = s_val_set.find(key);
    if (it == s_val_set.end()) {
        nvs_handle_t h;
        bool have = false;
        std::string v;
        if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
            size_t len = 0;
            if (nvs_get_str(h, key, nullptr, &len) == ESP_OK && len) {
                v.resize(len);
                nvs_get_str(h, key, v.data(), &len);
                v.resize(len ? len - 1 : 0);
                have = true;
            }
            nvs_close(h);
        }
        it = s_val_set.emplace(key, have).first;
        s_vals[key] = v;
    }
    return it->second ? s_vals[key] : std::string(def);
}

void set_value(const char* key, const std::string& v, bool erase_empty, bool persist) {
    std::lock_guard<std::mutex> lk(s_val_mu);
    const bool present = !(erase_empty && v.empty());
    s_vals[key] = v;
    s_val_set[key] = present;
    if (!persist) return;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (present) nvs_set_str(h, key, v.c_str());
    else nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

std::string load_blob(const char* key) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return {};
    size_t len = 0;
    std::string out;
    if (nvs_get_blob(h, key, nullptr, &len) == ESP_OK && len) {
        out.resize(len);
        nvs_get_blob(h, key, out.data(), &len);
    }
    nvs_close(h);
    if (secret_blob(key) && !out.empty()) {
        std::string plain;
        return open_kept(key, out, &plain) ? plain : std::string();
    }
    return out;
}

bool save_blob(const char* key, const std::string& value) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    const std::string stored = secret_blob(key) ? seal_kept(value) : value;
    esp_err_t err = nvs_set_blob(h, key, stored.data(), stored.size());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "save %s failed: %s", key, esp_err_to_name(err));
    return err == ESP_OK;
}

void erase_blob(const char* key) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

}  // namespace settings
