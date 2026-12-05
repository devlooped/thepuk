#include "bots.h"

#include <algorithm>
#include <cstring>
#include "cJSON.h"
#include "esp_log.h"
#include "ext.h"
#include "provider.h"
#include "settings.h"

static const char* TAG = "bots";

namespace {

std::vector<Bot> s_bots;
bool s_custom_order = false;
// NVS key of the roster in use: the active provider's (provider.h roster_key). Grok Bot's is "bots"; the custom
// order flag sits next to it ("bots_ord").
std::string s_key = "bots";
std::string order_key() { return s_key + "_ord"; }

void set_custom_order(bool on) {
    if (on == s_custom_order) return;
    s_custom_order = on;
    if (on) settings::save_blob(order_key().c_str(), "1");
    else settings::erase_blob(order_key().c_str());
}

std::string fold(const std::string& s) {
    std::string out = s;
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
    return out;
}

const char* str(cJSON* o, const char* k, const char* def = "") {
    cJSON* i = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(i) ? i->valuestring : def;
}

uint32_t parse_color(const char* s) {
    if (*s == '#') s++;
    return (uint32_t)strtoul(s, nullptr, 16) & 0xFFFFFF;
}

const char* const APP_SHAPES[APP_SHAPE_COUNT] = {
    "blob", "pebble", "bean", "egg", "squircle", "tablet", "capsule", "cylinder", "hex", "gem", "crystal", "wedge", "shield",
    "dome", "arch", "cloud", "teardrop", "leaf", "square", "sparkle", "clover", "flower", "heart", "house", "star", "pumpkin"};
const char* const DEFAULT_SHAPES[] = {"blob", "pebble", "squircle", "tablet", "wedge", "hex", "cloud", "teardrop"};
struct PaletteColor {
    const char* name;
    uint32_t rgb;
};
// Base palette; black is shown white on a dark screen, as the app does in dark mode.
const PaletteColor PALETTE[] = {{"black", 0xFFFFFF},  {"brown", 0x936439}, {"red", 0xFF263C},    {"orange", 0xFF6700},
                                {"yellow", 0xFF9800}, {"green", 0x00C972}, {"cyan", 0x00BCA6},   {"blue", 0x1084FE},
                                {"violet", 0x9159FE}, {"magenta", 0xFF309B}, {"gray", 0x777777}};
const char* const DEFAULT_COLORS[] = {"brown", "red", "orange", "yellow", "green", "cyan", "blue", "violet", "magenta", "gray"};

// FNV-1a over UTF-16 code units, matching Grok Bot's JavaScript hashBotId.
uint32_t hash_bot_id(const std::string& key) {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t c) { h = (h ^ c) * 16777619u; };
    for (size_t i = 0; i < key.size();) {
        unsigned char c = (unsigned char)key[i];
        uint32_t cp;
        int n;
        if (c < 0x80) cp = c, n = 1;
        else if ((c >> 5) == 6) cp = c & 0x1F, n = 2;
        else if ((c >> 4) == 14) cp = c & 0x0F, n = 3;
        else cp = c & 0x07, n = 4;
        for (int k = 1; k < n && i + k < key.size(); k++) cp = (cp << 6) | ((unsigned char)key[i + k] & 0x3F);
        i += n;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            mix(0xD800 + (cp >> 10));
            mix(0xDC00 + (cp & 0x3FF));
        } else {
            mix(cp);
        }
    }
    return h;
}

std::vector<std::string> str_list(cJSON* o, const char* k) {
    std::vector<std::string> out;
    cJSON* a = cJSON_GetObjectItem(o, k);
    cJSON* it;
    cJSON_ArrayForEach(it, a) {
        if (cJSON_IsString(it) && *it->valuestring) out.emplace_back(it->valuestring);
    }
    return out;
}

bool parse(const char* json, std::vector<Bot>& out) {
    cJSON* root = cJSON_Parse(json);
    if (!root) return false;
    cJSON* arr = cJSON_IsArray(root) ? root : cJSON_GetObjectItem(root, "bots");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        return false;
    }
    out.clear();
    cJSON* b;
    cJSON_ArrayForEach(b, arr) {
        Bot bot;
        bot.id = str(b, "id");
        bot.name = str(b, "name");
        bot.remote_id = str(b, "remote");
        if (bot.name.empty() || bot.remote_id.empty()) continue;  // not a Grok Bot (e.g. an old local persona)
        if (bot.id.empty()) bot.id = bot.name;
        bot.role = str(b, "role");
        bot.shape = bots::shape_from_str(str(b, "shape", "circle"));
        int app = bots::app_shape_from_str(str(b, "avatar"));
        if (app >= 0) bot.shape = app_shape(app);
        bot.color = parse_color(str(b, "color", "#F26B1D"));
        bot.session_id = str(b, "session");
        bot.voice_lang = str(b, "voice_lang");
        cJSON* vs = cJSON_GetObjectItem(b, "voice_speed");
        if (cJSON_IsNumber(vs)) bot.voice_speed = (float)vs->valuedouble;
        cJSON* tilt = cJSON_GetObjectItem(b, "tilt");
        if (cJSON_IsNumber(tilt)) bot.tilt = (float)tilt->valuedouble;
        bot.voice = str(b, "voice", "eve");
        bot.members = str_list(b, "members");
        bot.hidden = cJSON_IsTrue(cJSON_GetObjectItem(b, "hidden"));
        out.push_back(std::move(bot));
    }
    cJSON_Delete(root);
    return true;
}

}  // namespace

namespace bots {

void load() {
    std::string saved = settings::load_blob(s_key.c_str());
    if (!saved.empty() && !parse(saved.c_str(), s_bots)) ESP_LOGE(TAG, "saved roster is invalid");
    s_custom_order = !settings::load_blob(order_key().c_str()).empty();
    if (!s_custom_order) sort_by_name(s_bots);
    settings::erase_blob("activity");  // log from the old local-persona firmware
    ESP_LOGI(TAG, "%u bots loaded", (unsigned)s_bots.size());
}

void use(const char* key) {
    if (s_key == key) return;
    s_key = key;
    s_bots.clear();
    s_custom_order = false;
    load();
}

std::vector<Bot>& all() { return s_bots; }

std::vector<const Bot*> visible() {
    std::vector<const Bot*> out;
    for (const auto& b : s_bots)
        if (!b.hidden) out.push_back(&b);
    if (!out.empty()) return out;
    if (const Bot* chief = find(provider::active().default_chief())) return {chief};
    for (const auto& b : s_bots) out.push_back(&b);
    return out;
}

const Bot* find(const std::string& id) {
    for (auto& b : s_bots)
        if (b.id == id) return &b;
    return nullptr;
}

std::string to_json() { return to_json(s_bots); }

std::string to_json(const std::vector<Bot>& list) {
    cJSON* arr = cJSON_CreateArray();
    for (auto& b : list) {
        cJSON* o = cJSON_CreateObject();
        char color[8];
        snprintf(color, sizeof(color), "#%06lX", (unsigned long)b.color);
        cJSON_AddStringToObject(o, "id", b.id.c_str());
        cJSON_AddStringToObject(o, "name", b.name.c_str());
        cJSON_AddStringToObject(o, "role", b.role.c_str());
        cJSON_AddStringToObject(o, "shape", shape_to_str(b.shape));
        if (is_app_shape(b.shape)) cJSON_AddStringToObject(o, "avatar", app_shape_name(app_shape_index(b.shape)));
        cJSON_AddStringToObject(o, "color", color);
        cJSON_AddNumberToObject(o, "tilt", b.tilt);
        cJSON_AddStringToObject(o, "voice", b.voice.c_str());
        cJSON* mem = cJSON_AddArrayToObject(o, "members");
        for (auto& x : b.members) cJSON_AddItemToArray(mem, cJSON_CreateString(x.c_str()));
        cJSON_AddStringToObject(o, "remote", b.remote_id.c_str());
        cJSON_AddStringToObject(o, "session", b.session_id.c_str());
        if (b.voice_speed > 0) cJSON_AddNumberToObject(o, "voice_speed", b.voice_speed);
        if (!b.voice_lang.empty()) cJSON_AddStringToObject(o, "voice_lang", b.voice_lang.c_str());
        if (b.hidden) cJSON_AddTrueToObject(o, "hidden");
        cJSON_AddItemToArray(arr, o);
    }
    char* txt = cJSON_PrintUnformatted(arr);
    std::string out = txt ? txt : "[]";
    cJSON_free(txt);
    cJSON_Delete(arr);
    return out;
}

bool save_json(const char* json) {
    std::vector<Bot> parsed;
    if (!parse(json, parsed)) return false;
    bool reordered = parsed.size() != s_bots.size();
    for (size_t i = 0; !reordered && i < parsed.size(); i++) reordered = parsed[i].id != s_bots[i].id;
    if (reordered) set_custom_order(true);
    s_bots = std::move(parsed);
    return settings::save_blob(s_key.c_str(), to_json());
}

bool replace(std::vector<Bot> list) {
    s_bots = std::move(list);
    if (s_bots.empty()) set_custom_order(false);  // unlinked: the next account starts in name order
    return settings::save_blob(s_key.c_str(), to_json());
}

std::vector<Bot> load_for(const char* key, bool* custom) {
    if (s_key == key) {
        if (custom) *custom = s_custom_order;
        return s_bots;
    }
    std::vector<Bot> list;
    const std::string saved = settings::load_blob(key);
    if (!saved.empty() && !parse(saved.c_str(), list)) ESP_LOGE(TAG, "saved roster %s is invalid", key);
    const bool ordered = !settings::load_blob((std::string(key) + "_ord").c_str()).empty();
    if (!ordered) sort_by_name(list);
    if (custom) *custom = ordered;
    return list;
}

bool replace_for(const char* key, std::vector<Bot> list) {
    if (s_key == key) return replace(std::move(list));
    if (list.empty()) settings::erase_blob((std::string(key) + "_ord").c_str());
    return settings::save_blob(key, to_json(list));
}

std::string to_json_for(const char* key) { return s_key == key ? to_json() : to_json(load_for(key)); }

bool save_json_for(const char* key, const char* json) {
    if (s_key == key) return save_json(json);
    std::vector<Bot> parsed;
    if (!parse(json, parsed)) return false;
    const std::vector<Bot> old = load_for(key);
    bool reordered = parsed.size() != old.size();
    for (size_t i = 0; !reordered && i < parsed.size(); i++) reordered = parsed[i].id != old[i].id;
    if (reordered) settings::save_blob((std::string(key) + "_ord").c_str(), "1");
    return settings::save_blob(key, to_json(parsed));
}

bool custom_order() { return s_custom_order; }

void sort_by_name(std::vector<Bot>& list) {
    std::stable_sort(list.begin(), list.end(), [](const Bot& a, const Bot& b) { return fold(a.name) < fold(b.name); });
}

Shape shape_from_str(const char* s) {
    Shape custom;
    if (s && ext::custom_shape_from_str(s, &custom)) return custom;
    std::string v = s ? s : "";
    if (v == "square" || v == "squircle") return Shape::Square;
    if (v == "triangle") return Shape::Triangle;
    if (v == "hexagon") return Shape::Hexagon;
    if (v == "pill") return Shape::Pill;
    if (v == "diamond") return Shape::Diamond;
    return Shape::Circle;
}

const char* shape_to_str(Shape s) {
    if (is_custom_shape(s)) {
        if (const char* key = ext::custom_shape_to_str(s); key && *key) return key;
    }
    switch (legacy_shape(s)) {
        case Shape::Square: return "square";
        case Shape::Triangle: return "triangle";
        case Shape::Hexagon: return "hexagon";
        case Shape::Pill: return "pill";
        case Shape::Diamond: return "diamond";
        default: return "circle";
    }
}

const char* app_shape_name(int idx) { return idx >= 0 && idx < APP_SHAPE_COUNT ? APP_SHAPES[idx] : "blob"; }

int app_shape_from_str(const char* s) {
    if (!s || !*s) return -1;
    for (int i = 0; i < APP_SHAPE_COUNT; i++)
        if (!strcmp(s, APP_SHAPES[i])) return i;
    return -1;
}

bool app_color(const char* name, uint32_t* rgb) {
    if (!name) return false;
    for (const auto& c : PALETTE) {
        if (!strcmp(name, c.name)) {
            *rgb = c.rgb;
            return true;
        }
    }
    return false;
}

Shape legacy_shape(Shape s) {
    static const Shape MAP[APP_SHAPE_COUNT] = {
        Shape::Circle,  Shape::Circle,   Shape::Circle,  Shape::Circle,   Shape::Square, Shape::Square, Shape::Pill,
        Shape::Pill,    Shape::Hexagon,  Shape::Diamond, Shape::Diamond,  Shape::Triangle, Shape::Diamond,
        Shape::Square,  Shape::Square,   Shape::Circle,  Shape::Triangle, Shape::Diamond, Shape::Square,
        Shape::Circle,  Shape::Circle,   Shape::Circle,  Shape::Circle,   Shape::Square, Shape::Circle, Shape::Circle};
    int i = app_shape_index(s);
    return i >= 0 ? MAP[i] : s;
}

void resolve_avatar(const std::string& agent_id, const char* shape, const char* color, Shape* out_shape,
                    uint32_t* out_rgb) {
    const uint32_t hash = hash_bot_id(agent_id);
    uint32_t sh = hash;
    sh = (sh ^ (sh >> 16)) * 73244475u;
    sh = (sh ^ (sh >> 13)) * 3266489909u;
    sh = sh ^ (sh >> 16);
    // Palette sampler (the two version salts cancel out).
    uint32_t seed = hash + 1831565813u;
    uint32_t smp = (seed ^ (seed >> 15)) * (1u | seed);
    smp = (smp + ((smp ^ (smp >> 7)) * (61u | smp))) ^ smp;
    const double rnd = (double)(smp ^ (smp >> 14)) / 4294967296.0;
    const char* def_shape = DEFAULT_SHAPES[sh % 8];
    const char* def_color = DEFAULT_COLORS[(int)(rnd * 10)];

    int idx = app_shape_from_str(shape);
    if (idx < 0) idx = app_shape_from_str(def_shape);
    *out_shape = app_shape(idx);
    if (!app_color(color, out_rgb)) app_color(def_color, out_rgb);
}

}  // namespace bots
