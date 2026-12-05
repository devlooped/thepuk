#pragma once

// Client for the user's own Grok Bot agents (memory, tools, context), speaking the Grok Bot desktop app's
// Connect/JSON protocol directly, as the desktop app 1.0.1 sends it (same requests, fields and client headers).
// Unofficial: it may break when the app changes. All calls block; run them off the UI/app task.

#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

namespace grokbot {

enum class Err { Ok, Unauthorized, Refused, Failed, NoResponse, Network, Cancelled, Protocol };
const char* err_str(Err e);

bool linked();  // a token is stored

// ---- login (PKCE device flow: the user opens url on a phone/laptop and signs in) ----
struct Login {
    std::string url, uuid, verifier;
};
Login login_begin();
enum class Poll { Pending, Ok, Denied, Failed };
struct Token {
    std::string token, team;
};
// One poll request; on Ok fills *out. Nothing is stored: call link() (on the task that owns settings).
Poll login_poll(const Login& l, Token* out);
// Full blocking flow: polls with back-off up to ~20 minutes. keep_going() is checked between polls.
Poll login_wait(const Login& l, const std::function<bool()>& keep_going, Token* out);
void link(const Token& t);  // stores the token in settings (and saves)
void logout();

// ---- roster ----
struct Agent {
    std::string id;          // agentId
    std::string name, title, description;
    std::string shape, color;  // explicit avatar choice ("" = derive from id)
    std::string avatar_url, avatar_version;  // custom picture ("" = none); the version changes with a new upload
    std::string session_id;
    std::string voice_id, voice_lang;
    float voice_speed = 0;
    bool room = false;
    std::vector<std::string> members;
};
Err list_agents(std::vector<Agent>* out);

// Your time zone from the Grok Bot account (IANA, e.g. "Europe/Madrid"): the override set in the app, else the one the
// app reported from its computer. Sent like the app does, so the bot knows your local time. Kept across reboots.
Err refresh_time_zone();
std::string time_zone();  // "" until known

// How the Grok Bot app's sidebar groups the bots (GetGrokBotUserRuntimeSettings): the main agent (the chief, with the
// star), the pinned agents in order, and the named sections in order, each with its agentIds. Fetched with every bot
// sync, kept across reboots.
Err refresh_sidebar();
// As JSON for the setup page, with roster ids ("gb:<agentId>"):
// {"main":"gb:..","sections":[{"name":"Pablo","ids":["gb:..",..]},..],"pinned":["gb:..",..],"hidden":["gb:..",..]};
// "null" until known.
// hidden: bots hidden in the app (its "Hidden Bots"), still listed in their section there. The app's catch-all
// section ("Unassigned", id "__agents__") lists no ids: every bot in no other section belongs there.
std::string sidebar_json();
std::string sidebar_main();  // the app's chief as a roster id ("gb:<agentId>"), "" until known
std::vector<std::string> sidebar_pinned();  // the app's pinned agents as roster ids, in order; none until known

// ---- one conversational turn ----
enum class Prompt { Pending, Ready, Abort };
struct TurnCallbacks {
    // Supplies the user's text. Polled (about every 200 ms) once the transcript watch is open, so the watch can be
    // opened while the user is still speaking; return Pending until the text is known.
    std::function<Prompt(std::string* text)> prompt;
    // A bot message (upsert: the same entry_id may repeat with a longer text).
    std::function<void(const std::string& entry_id, const std::string& text)> on_message;
    // Short activity hint while the bot works ("" = idle).
    std::function<void(const std::string& activity)> on_activity;
    std::function<bool()> cancelled;
    // Optional: the language the user spoke ("es", "en-us"…), sent with the prompt.
    std::function<std::string()> language;
};

// Position in a bot's transcript.
struct Cursor {
    uint64_t seq = 0;  // 0 = not set
    uint32_t generation = 0;
};

// Sends the prompt into the bot's chat and follows the transcript until the bot finishes its turn.
// *end (optional) is where the turn stopped reading the transcript, for poll_messages().
Err run_turn(const std::string& agent_id, const std::string& session_id, const TurnCallbacks& cb,
             std::string* detail = nullptr, Cursor* end = nullptr);

// Bot messages after *cur, oldest first (polling; at most the newest 20 rows). An unset cursor is set to the current
// end and returns nothing; so does a transcript that was cleared since.
struct BotMessage {
    std::string id, text;
    std::string channel;  // "voice:<call id>" when the bot addressed it to a voice call ("" = the chat)
};
Err poll_messages(const std::string& agent_id, const std::string& session_id, Cursor* cur,
                  std::vector<BotMessage>* out);

// ---- voice calls (the app's speech-to-speech mode on xAI's realtime API) ----
struct VoiceSecret {
    std::string client_secret, model, websocket_url;
    int64_t expires_at = 0;  // unix seconds
};
Err mint_voice_secret(VoiceSecret* out);
// GrokBotService/VoiceCallHarnessSession and /VoiceCallHarnessTool with a protobuf-JSON body. On Ok, *out is the
// parsed response (caller frees with cJSON_Delete; passed as void* to keep cJSON out of this header).
Err voice_harness(const char* method, const std::string& json, void** out);

// Diagnostics: raw unary RPC (JSON in/out). Returns the HTTP status.
int raw_rpc(const std::string& service, const std::string& method, const std::string& json, std::string* out);

}  // namespace grokbot
