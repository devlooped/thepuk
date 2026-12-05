#pragma once

#include <stdint.h>
#include <string>
#include <vector>

// Legacy built-in shapes, plus the 26 Grok Bot app shapes at APP_SHAPE_BASE + index (see bots::app_shape_name).
enum class Shape : uint8_t { Circle, Square, Triangle, Hexagon, Pill, Diamond };
constexpr uint8_t APP_SHAPE_BASE = 16;
constexpr int APP_SHAPE_COUNT = 26;
inline bool is_app_shape(Shape s) { return (uint8_t)s >= APP_SHAPE_BASE && (uint8_t)s < APP_SHAPE_BASE + APP_SHAPE_COUNT; }
inline int app_shape_index(Shape s) { return is_app_shape(s) ? (uint8_t)s - APP_SHAPE_BASE : -1; }
inline Shape app_shape(int idx) { return (Shape)(APP_SHAPE_BASE + idx); }
// Extension-provided custom avatar shapes: CUSTOM_SHAPE_BASE + index.
constexpr uint8_t CUSTOM_SHAPE_BASE = 64;
constexpr int CUSTOM_SHAPE_MAX = 64;  // 64..127
inline bool is_custom_shape(Shape s) {
    return (uint8_t)s >= CUSTOM_SHAPE_BASE && (uint8_t)s < CUSTOM_SHAPE_BASE + CUSTOM_SHAPE_MAX;
}
inline int custom_shape_index(Shape s) { return is_custom_shape(s) ? (uint8_t)s - CUSTOM_SHAPE_BASE : -1; }
inline Shape custom_shape(int idx) { return (Shape)(CUSTOM_SHAPE_BASE + idx); }

// A Grok Bot agent (or room) as shown on the puck. The roster is synced from the user's Grok Bot account;
// each turn goes to the real bot, so memory, tools and context live there.
struct Bot {
    std::string id;          // "gb:" + remote_id
    std::string name;
    std::string role;        // agent title, e.g. "Chief of Staff"
    Shape shape = Shape::Circle;
    uint32_t color = 0xF26B1D;
    float tilt = 0;          // resting tilt in degrees
    std::string voice = "eve";
    std::vector<std::string> members;  // non-empty = room made of these bot ids

    std::string remote_id;   // Grok Bot agentId
    std::string session_id;  // Grok Bot viewer session ("" = default session)
    float voice_speed = 0;   // 0 = default
    std::string voice_lang;  // "" = auto
    bool hidden = false;     // kept in the roster (and synced) but not shown when swiping
    // Custom picture on Grok Bot (photos.h). Not saved: comes with every sync, and the picture is downloaded then.
    std::string avatar_url, avatar_version;
};

namespace bots {
void load();                           // from NVS; empty until the first Grok Bot sync
// Switches to another provider's roster (its NVS key, provider.h roster_key) and loads it. Each provider keeps its
// own, so switching back finds the order and the hidden bots as they were.
void use(const char* key);
std::vector<Bot>& all();
// Bots shown on the puck, in swipe order. If every one is hidden: the provider's own chief alone (Grok Bot: the chief
// in its app), else all of them. Valid until the roster changes.
std::vector<const Bot*> visible();
const Bot* find(const std::string& id);
std::string to_json();
std::string to_json(const std::vector<Bot>& list);
bool save_json(const char* json);      // validate + persist + replace roster (portal reorder/show/hide)
bool replace(std::vector<Bot> list);   // persist + replace roster
// Any provider's roster by its key (provider.h roster_key), in use or not: the setup page shows and edits each
// assistant's bots on its own page, and a sync for one that isn't in use lands in its own roster.
std::vector<Bot> load_for(const char* key, bool* custom_order = nullptr);
bool replace_for(const char* key, std::vector<Bot> list);
std::string to_json_for(const char* key);
bool save_json_for(const char* key, const char* json);
// Name order (A-Z) until the user reorders bots in the portal; synced rosters keep it.
bool custom_order();
void sort_by_name(std::vector<Bot>& list);

Shape shape_from_str(const char* s);
const char* shape_to_str(Shape s);  // legacy name (app shapes map to their nearest legacy shape)

// Grok Bot app avatars.
const char* app_shape_name(int idx);
int app_shape_from_str(const char* s);                 // -1 if unknown
bool app_color(const char* name, uint32_t* rgb);       // palette colour as shown on a dark screen
Shape legacy_shape(Shape s);                           // nearest legacy shape
// Grok Bot's default avatar for an agentId; explicit shape/colour names win when valid.
void resolve_avatar(const std::string& agent_id, const char* shape, const char* color, Shape* out_shape,
                    uint32_t* out_rgb);
}  // namespace bots
