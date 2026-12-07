#pragma once

// AI providers (doc/providers.md): the services a puck can talk to through your own account there. One is active
// at a time, picked by the setting `provider` ("" = Grok Bot, so pucks from before keep working unchanged). The app,
// the UI and botlink reach the active provider's account, assistants and voice calls only through this interface;
// each provider brings its own sign-in, its own transport and its own screen (ui::Scene).
//
// Threading follows the rest of the app: everything that touches settings or the roster runs on the app task
// (noted below); the network calls block and run on worker tasks.

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "bots.h"
#include "ui.h"

namespace ext {
struct PageRenderer;  // ext.h
}

namespace provider {

struct Caps {
    bool many_assistants;   // a roster to sync and swipe through (Grok Bot), or a single assistant
    bool server_talk_over;  // the server hears you talk over it itself; otherwise the puck's talk-over path decides
    bool classic_fallback;  // botlink's classic path (xAI STT -> text turn -> TTS) stands in when a call can't start
    bool tasks;             // work the assistant does in the background, whose answers land later (news dots)
    bool open_conversation; // a conversation stays open until you end it (Hang up), not a few seconds after a reply;
                            // the server hears when you've finished, so a tap while listening sends nothing
    bool word_pill;         // the bot's words flash in a pill as it talks (the setting show_words); off: never shown
};

// botlink's side of a voice session: the same hooks voicecall takes.
struct Hooks {
    // Posts a botlink::Event (type is botlink::Event::Type).
    void (*post)(int type, uint32_t turn, const std::string& text, uint32_t start, uint32_t samples, bool auth);
    uint32_t (*current)();                    // botlink's live turn (0 = none)
    uint32_t (*adopt)(const std::string& agent);  // a turn for speech the assistant starts on its own (0 = refused)
    void (*fallback)(uint32_t turn);          // the call can't be set up: run this turn the classic way
};

// One of a provider's own settings, as the setup page shows it (doc/providers.md, "Settings each provider
// describes"). Its value is a string, in /api/settings and in /api/state's `settings` under `key`.
struct Field {
    std::string key;
    // "switch", "select", "text", or "secret": text the page never gets back (a key, a token): /api/state has "" under
    // `key` and whether one is saved under `key`_set (setting() non-empty); an empty value from the page is ignored.
    std::string type;
    std::string label;
    std::string help;   // under the label ("" = none)
    std::vector<std::pair<std::string, std::string>> options;  // select: value, label
    // select: more options from elsewhere, after `options`: "bots" (the roster) or "account:<member>" (a list of
    // {id, name} in /api/account/<provider>).
    std::string options_from;
    std::string on;     // switch: the value when on (off is "")
    std::string show_key, show_value;  // shown only while that setting has that value ("" = always)
    // select: the "" choice says who the default is, when known: empty_label with {name} filled in from default_from,
    // "chief" (default_chief()) or "account:<member>" (an id in /api/account/<provider>, looked up in options_from's
    // list). Otherwise the "" option's own label ({first}: the first choice's name).
    std::string empty_label, default_from;
    // select: the voice the assistant speaks with. The puck's own settings offer it too, as their Voice page, while it
    // shows (show_key), with the same choices; account options (options_from "account:<member>") are read from
    // link_extra_json(). One per provider.
    bool voice = false;
    // Needed to sign in (a token the service asks for at sign-in): shown while signed out too, where the other
    // settings wait until the account is signed in.
    bool sign_in = false;
    // A page to open for it ("" = none), as a button under the field: where to get the value, say.
    std::string link_url, link_label;
};

// One text turn of botlink's classic path (xAI STT -> this turn -> xAI TTS), for providers with classic_fallback.
enum class Prompt { Pending, Ready, Abort };
struct TextTurn {
    // Supplies the user's text, polled (about every 200 ms) while the speech is still being transcribed: Pending
    // until it is known.
    std::function<Prompt(std::string* text)> prompt;
    std::function<std::string()> language;  // the language the user spoke ("es", "en-us"…), "" if unknown
    // An assistant message (upsert: the same id may repeat with a longer text).
    std::function<void(const std::string& id, const std::string& text)> on_message;
    std::function<void(const std::string& activity)> on_activity;  // a short hint while it works ("" = idle)
    std::function<bool()> cancelled;
};
struct TurnResult {
    enum End { Ok, Cancelled, Failed } end = Failed;
    std::string error;  // Failed: shown on the puck
    bool auth = false;  // Failed because the sign-in no longer works
};

// One sign-in attempt. The provider keeps what it needs in `state` (opaque to the app), so an attempt that was
// cancelled can never poll or store a newer one.
struct Link {
    std::string url;   // QR on the puck, link on the setup page
    std::string code;  // what you type there ("" when opening the URL is enough)
    // What the setup page says while it waits, in place of its own "sign in and enter this code" ("" = that): for a
    // sign-in with no page to open, such as pairing from a phone app. The code still shows, under it.
    std::string prompt;
    std::shared_ptr<void> state;
};
enum class LinkResult { Ok, Denied, Failed };

class Provider {
public:
    virtual ~Provider() = default;

    virtual const char* id() const = 0;    // "grok": the value of the setting `provider`, and of /api/state
    virtual const char* name() const = 0;  // "Grok Bot": the setup page, notices and hints
    virtual Caps caps() const = 0;

    // ---- account ----
    virtual bool linked() = 0;
    // Starts a sign-in: fills url/code to show. Then link_wait() (blocking, off the app task) follows it until it
    // ends or keep_going() turns false (a result after that is ignored), and link_store() keeps the credential
    // (app task).
    virtual bool link_begin(Link* out) = 0;
    virtual LinkResult link_wait(Link& link, const std::function<bool()>& keep_going) = 0;
    virtual void link_store(Link& link) = 0;
    virtual void unlink() = 0;  // app task: forget the credential and what was synced from the account
    // A sentence to read before signing in ("" = none), e.g. when an account setting must be enabled first.
    virtual std::string link_hint() { return std::string(); }
    // A page that explains the sign-in ("" = none): the setup page links it after link_hint() as "Read more".
    virtual std::string link_help() { return std::string(); }
    // How the sign-in goes: a page to open (false: Link::url is opened in a new tab) or a code to type there (true).
    virtual bool link_with_code() { return false; }
    // Or something pasted on the setup page, checked and kept by link_paste() (blocking, off the app task; false and
    // *err, short, when the service refuses it). link_hint() says what to paste.
    virtual bool link_with_paste() { return false; }
    // Or an email first (the service emails a sign-in link): link_email() sends it (blocking, off the app task; false
    // and *err, short, on failure), then what the email gives is pasted (link_paste()). Implies the paste step:
    // link_with_paste() may stay false.
    virtual bool link_with_email() { return false; }
    virtual bool link_email(const std::string& email, std::string* err) {
        (void)email;
        *err = "unsupported";
        return false;
    }
    virtual bool link_paste(const std::string& value, std::string* err) {
        (void)value;
        *err = "unsupported";
        return false;
    }
    // The setup page's question before signing out ("" = a plain one).
    virtual std::string unlink_confirm() { return std::string(); }
    // More of this account for its setup-page card, as JSON object members ("" = none). App task. A member
    // "summary" ([["Plan","Max"],["Organization","…"]], short label-value pairs) is shown under "Signed in";
    // "email_hint" fills in the address of an email sign-in (link_with_email).
    virtual std::string link_extra_json() { return std::string(); }
    // Members this provider adds to /api/state, for its part of the setup page ("" = none; Grok Bot: "sidebar").
    virtual std::string state_extra_json() { return std::string(); }
    // A test build's USB console line this provider handles (its own test commands): true when it took it. It logs its
    // own answers.
    virtual bool console_command(const std::string& line) {
        (void)line;
        return false;
    }

    // ---- its own settings (the setup page draws them from fields()) ----
    virtual std::vector<Field> fields() { return {}; }
    virtual std::string setting(const std::string& key) {
        (void)key;
        return std::string();
    }
    // A value from the setup page: checked, then stored (app task). An invalid one is ignored.
    virtual void apply_setting(const std::string& key, const std::string& value) { (void)key, (void)value; }

    // ---- assistants ----
    // The account's assistants as roster bots (blocking, off the app task). On failure *err is short and shown on
    // the setup page.
    virtual bool fetch_roster(std::vector<Bot>* out, std::string* err) = 0;
    // A fresh roster merged into the current one, keeping your order and what you hid (app task).
    virtual std::vector<Bot> merge_roster(const std::vector<Bot>& current, const std::vector<Bot>& remote) = 0;
    // The roster id of the assistant Jarvis mode talks to when none is picked ("" = the first bot).
    virtual std::string default_chief() { return std::string(); }
    // One chief and no pages to swipe (Grok Bot's Jarvis mode): every turn goes to chief(), no news dots.
    virtual bool one_chief() { return false; }
    // The roster id one_chief() talks to: the one picked in setup if it is still there, else default_chief().
    virtual std::string chief() { return default_chief(); }
    // The voice a turn with this bot speaks with (Jarvis mode: the voice picked in setup). App task.
    virtual std::string voice(const Bot& bot) { return bot.voice; }
    // Changes whenever the screen or the chief must be rebuilt after a settings change (Grok Bot: mode and chief).
    virtual std::string view_key() { return std::string(); }
    // NVS key of this provider's roster (bots.h): each keeps its own, so switching back finds your order and what
    // you hid. Grok Bot's is "bots", the key pucks always had.
    virtual const char* roster_key() { return "bots"; }
    // Shown when you're signed in but the account has no assistant yet.
    virtual std::string no_assistant_hint() = 0;
    // What the setup page calls default_chief() ("" = "Chief").
    virtual std::string chief_label() { return std::string(); }

    // ---- assistants made on the setup page ----
    // Optional: for a service with no remote list of agents, assistants can be defined on the setup page.
    virtual bool makes_assistants() { return false; }
    // Before upsert_assistant(): asks the service whether what the setup page sent is usable.
    // False and *err (short, shown on the page) when it isn't. Blocking, on the web server's task, not the app's.
    virtual bool check_assistant(const std::string& json, std::string* err) {
        (void)json, (void)err;
        return true;
    }
    virtual std::vector<Field> assistant_fields() { return {}; }
    virtual std::string assistants_json() { return "[]"; }
    // Adds (no or unknown "id") or changes one; *id: its id. False and *err (short) when refused. App task; the
    // roster is resynced after.
    virtual bool upsert_assistant(const std::string& json, std::string* id, std::string* err) {
        (void)json, (void)id;
        *err = "unsupported";
        return false;
    }
    virtual bool remove_assistant(const std::string& id) {
        (void)id;
        return false;
    }
    // Whether the provider has an account to sign in to (false: none, it's ready as it is).
    virtual bool needs_account() { return true; }

    // ---- the screen ----
    virtual ui::Scene scene() = 0;
    // How the bot pages (Scene::Bots) draw each bot: built-in avatars, or an extension renderer (Custom).
    virtual ui::PageStyle page_style() { return ui::PageStyle::Grok; }
    virtual const char* page_style_name() { return "default"; }
    // An assistant that draws its bot pages itself (page_style() Custom): its renderer (ext.h). None: the
    // extension's (ext::custom_page_renderer()).
    virtual const ext::PageRenderer* page_renderer() { return nullptr; }
    // The screen it draws itself, when scene() is ui::Scene::Custom.
    virtual const ui::CustomScene* custom_scene() { return nullptr; }

    // ---- the voice session (botlink owns the turns and the classic fallback) ----
    virtual void session_init(const Hooks& hooks) = 0;
    virtual bool usable() = 0;  // signed in, and calls haven't been failing lately
    virtual bool call_open() = 0;
    virtual bool call_ready() = 0;
    virtual void start(uint32_t turn, const Bot& bot) = 0;
    virtual void feed(const int16_t* pcm, size_t samples) = 0;  // the mic, as botlink::feed gets it
    virtual float send_progress() = 0;
    virtual void commit() = 0;
    virtual std::vector<int16_t> take_mic() = 0;  // closes the call's mic, handing over what wasn't sent
    virtual void cancel(uint32_t turn) = 0;
    virtual void hang_up() = 0;
    virtual std::vector<std::string> news() { return {}; }
    virtual bool work_pending() { return false; }
    virtual void set_viewing(const std::string&) {}
    // The classic path's text turn with this bot (blocking, on botlink's turn task). Only with classic_fallback.
    virtual TurnResult text_turn(const Bot& bot, const TextTurn& turn) {
        (void)bot, (void)turn;
        return {TurnResult::Failed, "Couldn't start the voice call", false};
    }
};

Provider& active();                     // the setting `provider` (an id); fallback() when it isn't in this build
Provider* find(const std::string& id);  // nullptr if no such provider
// Every provider in this build, the default first (generated by providers/providers.cmake: the build's list, not the core's).
std::vector<Provider*> all();
// The same, in the order people see them: by name, A to Z (the setup page's list, the puck's chooser and its
// Assistant page, whose choices are indexes into it).
std::vector<Provider*> by_name();
Provider& fallback();                   // the default: all().front(), for a puck with no `provider` stored
// For the setup page (/api/state): [{"id","name","linked","active"}]. App task.
std::string state_json();

}  // namespace provider
