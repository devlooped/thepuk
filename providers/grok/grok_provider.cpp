// Grok Bot as a provider (provider.h): the Grok Bot app's account (grokbot.*), its bots, and voice calls on xAI's
// realtime API (voicecall.*). botlink's classic path (xAI STT and TTS with an xAI key) stands in when a call can't
// start. Its screen is the bot pages, or the Jarvis HUD in Jarvis mode.

#include <algorithm>
#include <memory>
#include <set>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "grokbot.h"
#include "provider.h"
#include "settings.h"
#include "voicecall.h"

static const char* TAG = "grok";

namespace provider {
namespace {

// One sign-in to the Grok Bot app (PKCE): the attempt, then its token.
struct GrokLink {
    grokbot::Login login;
    grokbot::Token token;
};

// The user's Grok Bot agents as thepuk bots ("gb:<agentId>").
bool fetch_agents(std::vector<Bot>* out, std::string* err) {
    std::vector<grokbot::Agent> agents;
    grokbot::Err e = grokbot::list_agents(&agents);
    if (e != grokbot::Err::Ok) {
        *err = e == grokbot::Err::Unauthorized ? "Grok Bot sign-in expired" : grokbot::err_str(e);
        return false;
    }
    grokbot::refresh_time_zone();  // with every bot sync; a failure keeps the zone already known
    grokbot::refresh_sidebar();    // the app's chief and sections, for the setup page; a failure keeps the last
    out->clear();
    for (const auto& a : agents) {
        if (a.id.empty() || a.name.empty()) continue;
        Bot b;
        b.id = "gb:" + a.id;
        b.name = a.name;
        b.role = a.title;
        bots::resolve_avatar(a.id, a.shape.c_str(), a.color.c_str(), &b.shape, &b.color);
        b.avatar_url = a.avatar_url;
        b.avatar_version = a.avatar_version;
        b.voice = a.voice_id.empty() ? "eve" : a.voice_id;
        b.voice_speed = a.voice_speed;
        b.voice_lang = a.voice_lang;
        b.remote_id = a.id;
        b.session_id = a.session_id;
        for (const auto& m : a.members) b.members.push_back("gb:" + m);
        out->push_back(std::move(b));
    }
    return true;
}

// The first sync's bots on the puck; the rest wait in On Grok Bot on the setup page. The ones pinned in the Grok Bot
// app always (few people pin many). With a chief in the app (its main agent, the star), nothing else: with no bot on
// the puck it shows the chief alone (bots::visible). Without one, all of them up to MANY_BOTS; more, and the first by
// name stands in when none is pinned, as a long swipe is a chore and the page adds the rest.
constexpr size_t MANY_BOTS = 5;
void pick_first_bots(std::vector<Bot>& list) {
    const std::string main = grokbot::sidebar_main();
    const bool chief = std::any_of(list.begin(), list.end(), [&](const Bot& b) { return b.id == main; });
    if (!chief && list.size() <= MANY_BOTS) return;
    const std::vector<std::string> pinned = grokbot::sidebar_pinned();
    bool any = false;
    for (Bot& b : list) {
        b.hidden = std::find(pinned.begin(), pinned.end(), b.id) == pinned.end();
        any = any || !b.hidden;
    }
    if (!any && !chief) {
        std::vector<Bot> by_name = list;
        bots::sort_by_name(by_name);
        for (Bot& b : list)
            if (b.id == by_name.front().id) b.hidden = false;
    }
    const int shown = (int)std::count_if(list.begin(), list.end(), [](const Bot& b) { return !b.hidden; });
    ESP_LOGI(TAG, "first sync: %d of %u bots on the puck%s", shown, (unsigned)list.size(),
             chief ? ", and the chief in the Grok Bot app" : "");
}

// Merges a fresh remote roster into the current one, keeping the user's order and visibility:
// - first sync (*seen empty, or the roster is empty): all remote bots, on the puck as pick_first_bots says;
// - later: bots are refreshed in place (keeping hidden), vanished ones removed, new agents (not in *seen)
//   appended, and seen agents missing from the roster (removed by older firmware) appended hidden. A new agent
//   comes in hidden once the user has hidden any bot (a picked set stays as picked), visible otherwise.
// *seen is updated to every remote agentId.
std::vector<Bot> merge(const std::vector<Bot>& current, const std::vector<Bot>& remote,
                       std::vector<std::string>* seen) {
    std::set<std::string> was_seen(seen->begin(), seen->end());
    seen->clear();
    for (const auto& r : remote) seen->push_back(r.remote_id);
    auto fresh = [&](const std::string& remote_id) -> const Bot* {
        for (const auto& r : remote)
            if (r.remote_id == remote_id) return &r;
        return nullptr;
    };
    std::vector<Bot> out;
    if (was_seen.empty() || current.empty()) {
        out = remote;
        if (!out.empty()) pick_first_bots(out);
        return out;
    }
    // Someone who hid bots picked the ones to swipe through: a bot made in the app later stays out of that set
    // until they show it (it is in On Grok Bot on the setup page). Seen: a new bot on Grok Bot came in visible
    // among 2 picked of 23 and changed the swipe order.
    const bool picked = std::any_of(current.begin(), current.end(), [](const Bot& b) { return b.hidden; });
    std::set<std::string> present;
    for (const auto& x : current) {
        if (const Bot* r = fresh(x.remote_id)) {
            out.push_back(*r);
            out.back().hidden = x.hidden;
            present.insert(x.remote_id);
        }
    }
    for (const auto& r : remote) {
        if (present.count(r.remote_id)) continue;
        out.push_back(r);
        out.back().hidden = picked || was_seen.count(r.remote_id) > 0;
        ESP_LOGI(TAG, "new bot from Grok Bot: %s%s", r.name.c_str(), out.back().hidden ? " (hidden: you picked your bots)" : "");
    }
    return out;
}

// Grok Bot's own settings (settings::value): the setup page's names, and the NVS keys pucks always had.
// mode "" = normal (swipe between bots), "jarvis" = one chief bot behind a HUD; chief: the bot Jarvis mode talks to;
// jvoice: the male xAI voice Jarvis mode speaks with (one of JARVIS_VOICES); gbseen: the agentIds already offered,
// comma-separated (a bot you deleted stays deleted).
constexpr const char* JARVIS_VOICES[] = {"zenith", "rigel", "orion", "perseus"};
const char* nvs_key(const std::string& key) {
    if (key == "mode") return "mode";
    if (key == "chief") return "chief";
    if (key == "jarvis_voice") return "jvoice";
    return nullptr;
}
bool jarvis_mode() { return settings::value("mode") == "jarvis"; }
std::string jarvis_voice() { return settings::value("jvoice", JARVIS_VOICES[0]); }

std::string err_message(grokbot::Err e, const Bot& bot) {
    switch (e) {
        case grokbot::Err::Unauthorized: return "Sign in to Grok Bot again";
        case grokbot::Err::Refused: return bot.name + " didn't accept the message";
        case grokbot::Err::NoResponse: return bot.name + " didn't answer";
        case grokbot::Err::Network: return "Couldn't reach Grok Bot";
        default: return bot.name + " had a problem";
    }
}

class Grok : public Provider {
public:
    const char* id() const override { return "grok"; }
    const char* name() const override { return "Grok Bot"; }
    Caps caps() const override {
        Caps c{};
        c.many_assistants = true;
        c.server_talk_over = false;
        c.classic_fallback = true;
        c.tasks = true;
        c.word_pill = true;
        return c;
    }

    // ---- account ----
    bool linked() override { return grokbot::linked(); }
    bool link_begin(Link* out) override {
        auto st = std::make_shared<GrokLink>();
        st->login = grokbot::login_begin();
        out->url = st->login.url;
        out->code.clear();
        out->state = st;
        return true;
    }
    LinkResult link_wait(Link& link, const std::function<bool()>& keep_going) override {
        auto* st = static_cast<GrokLink*>(link.state.get());
        const grokbot::Poll p = grokbot::login_wait(st->login, keep_going, &st->token);
        if (p == grokbot::Poll::Ok) return LinkResult::Ok;
        return p == grokbot::Poll::Denied ? LinkResult::Denied : LinkResult::Failed;
    }
    void link_store(Link& link) override { grokbot::link(static_cast<GrokLink*>(link.state.get())->token); }
    void unlink() override {
        grokbot::logout();
        settings::set_value("gbseen", "");
    }

    // ---- assistants ----
    bool fetch_roster(std::vector<Bot>* out, std::string* err) override { return fetch_agents(out, err); }
    std::vector<Bot> merge_roster(const std::vector<Bot>& current, const std::vector<Bot>& remote) override {
        const std::string was_seen = settings::value("gbseen");
        std::vector<std::string> seen;
        for (size_t p = 0; p < was_seen.size();) {
            size_t c = was_seen.find(',', p);
            if (c == std::string::npos) c = was_seen.size();
            if (c > p) seen.push_back(was_seen.substr(p, c - p));
            p = c + 1;
        }
        std::vector<Bot> merged = merge(current, remote, &seen);
        // No Jarvis chief picked yet (a new puck): the Grok Bot app's chief, the bot with the star there.
        if (settings::value("chief").empty()) {
            const std::string main = grokbot::sidebar_main();
            for (const auto& b : merged) {
                if (b.id != main) continue;
                settings::set_value("chief", main);
                ESP_LOGI(TAG, "Jarvis chief: %s, the chief in the Grok Bot app", b.name.c_str());
                break;
            }
        }
        std::string joined;
        for (const auto& s : seen) joined += (joined.empty() ? "" : ",") + s;
        if (joined != was_seen) settings::set_value("gbseen", joined);
        return merged;
    }
    // Without a chief picked (or if it is gone), the chief of the Grok Bot app stands in.
    std::string default_chief() override { return grokbot::sidebar_main(); }
    // The Grok Bot app's sidebar sections, which group the bots on the setup page.
    std::string state_extra_json() override { return "\"sidebar\":" + grokbot::sidebar_json(); }
    // The account card's summary (the page adds how many bots): the account's time zone, when known.
    std::string link_extra_json() override {
        const std::string tz = grokbot::time_zone();
        if (tz.empty()) return std::string();
        cJSON* o = cJSON_CreateObject();
        cJSON* row = cJSON_CreateArray();
        cJSON_AddItemToArray(row, cJSON_CreateString("Time zone"));
        cJSON_AddItemToArray(row, cJSON_CreateString(tz.c_str()));
        cJSON_AddItemToArray(cJSON_AddArrayToObject(o, "summary"), row);
        char* txt = cJSON_PrintUnformatted(o);
        std::string out = txt ? txt : "";
        cJSON_free(txt);
        cJSON_Delete(o);
        return out;
    }
    bool one_chief() override { return jarvis_mode(); }
    std::string chief() override {
        const std::string picked = settings::value("chief");
        return bots::find(picked) ? picked : default_chief();
    }
    // Jarvis mode speaks with the male xAI voice picked in setup, whatever voice the chief has in the app.
    std::string voice(const Bot& bot) override { return one_chief() ? jarvis_voice() : bot.voice; }
    std::string view_key() override { return settings::value("mode") + '\n' + settings::value("chief"); }

    // ---- its settings ----
    std::vector<Field> fields() override {
        Field mode{"mode", "switch", "Jarvis mode", "Talk to one chief bot, no swiping"};
        mode.on = "jarvis";
        Field chief{"chief", "select", "Chief bot"};
        chief.options.push_back({"", "First bot ({first})"});
        chief.options_from = "bots";
        chief.empty_label = "The Grok Bot app's chief ({name})";
        chief.default_from = "chief";
        chief.show_key = "mode", chief.show_value = "jarvis";
        Field voice{"jarvis_voice", "select", "Voice"};
        for (const char* v : JARVIS_VOICES) {
            std::string label = v;
            label[0] = (char)(label[0] - 'a' + 'A');
            voice.options.push_back({v, label});
        }
        voice.show_key = "mode", voice.show_value = "jarvis";
        voice.voice = true;
        return {mode, chief, voice};
    }
    std::string setting(const std::string& key) override {
        if (key == "jarvis_voice") return jarvis_voice();
        const char* k = nvs_key(key);
        return k ? settings::value(k) : std::string();
    }
    void apply_setting(const std::string& key, const std::string& v) override {
        if (key == "mode") {
            settings::set_value("mode", v == "jarvis" ? "jarvis" : "");
            // Turned on without a chief that's still on the puck: the Grok Bot app's chief, else the first bot shown.
            if (v == "jarvis" && !bots::find(settings::value("chief")) && !bots::all().empty()) {
                const Bot* app = bots::find(default_chief());
                settings::set_value("chief", app ? app->id : bots::visible().front()->id);
            }
        }
        else if (key == "chief") settings::set_value("chief", v);
        else if (key == "jarvis_voice") {
            for (const char* jv : JARVIS_VOICES)
                if (v == jv) settings::set_value("jvoice", jv);
        }
    }
    std::string no_assistant_hint() override { return "Create a bot in the Grok Bot app"; }
    std::string chief_label() override { return "Chief in the Grok Bot app"; }
    std::string unlink_confirm() override {
        return "Sign out of Grok Bot? Its bots are removed from the puk (they stay in the app).";
    }

    // ---- the screen ----
    ui::Scene scene() override { return jarvis_mode() ? ui::Scene::Jarvis : ui::Scene::Bots; }

    // ---- the voice session: xAI realtime calls set up through Grok Bot ----
    void session_init(const Hooks& h) override { voicecall::init({h.post, h.current, h.adopt, h.fallback}); }
    bool usable() override { return voicecall::usable(); }
    bool call_open() override { return voicecall::call_open(); }
    bool call_ready() override { return voicecall::call_ready(); }
    void start(uint32_t turn, const Bot& bot) override { voicecall::start(turn, bot); }
    void feed(const int16_t* pcm, size_t samples) override { voicecall::feed(pcm, samples); }
    float send_progress() override { return voicecall::mic_send_progress(); }
    void commit() override { voicecall::commit(); }
    std::vector<int16_t> take_mic() override { return voicecall::take_mic(); }
    void cancel(uint32_t turn) override { voicecall::cancel(turn); }
    void hang_up() override { voicecall::hang_up(); }
    // The classic path's turn: the prompt into the bot's chat, its messages followed until it finishes.
    TurnResult text_turn(const Bot& bot, const TextTurn& t) override {
        grokbot::TurnCallbacks cb;
        cb.prompt = [&t](std::string* text) {
            switch (t.prompt(text)) {
                case Prompt::Ready: return grokbot::Prompt::Ready;
                case Prompt::Pending: return grokbot::Prompt::Pending;
                default: return grokbot::Prompt::Abort;
            }
        };
        cb.language = t.language;
        cb.on_message = t.on_message;
        cb.on_activity = t.on_activity;
        cb.cancelled = t.cancelled;
        std::string detail;
        const int64_t t0 = esp_timer_get_time();
        const grokbot::Err e = grokbot::run_turn(bot.remote_id, bot.session_id, cb, &detail);
        ESP_LOGI("botlink", "turn with %s: %s %s (%lld ms)", bot.name.c_str(), grokbot::err_str(e), detail.c_str(),
                 (long long)((esp_timer_get_time() - t0) / 1000));
        TurnResult r;
        if (e == grokbot::Err::Ok) r.end = TurnResult::Ok;
        else if (e == grokbot::Err::Cancelled) r.end = TurnResult::Cancelled;
        else {
            r.error = err_message(e, bot);
            r.auth = e == grokbot::Err::Unauthorized;
        }
        return r;
    }
    std::vector<std::string> news() override { return voicecall::news(); }
    bool work_pending() override { return voicecall::work_pending(); }
    void set_viewing(const std::string& agent) override { voicecall::set_viewing(agent); }
};

}  // namespace

Provider& provider_grok() {
    static Grok g;
    return g;
}

}  // namespace provider
