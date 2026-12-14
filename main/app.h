#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "provider.h"
#include "ui.h"

struct Bot;

namespace app {

void start(bool setup_mode);  // builds the UI, starts networking and the app task

// Executes fn synchronously on the app task (which owns settings and UI state).
void run_on_app(const std::function<void()>& fn);

// Posts an extension event code to the app task (delivered to ext::on_app_event).
void post_ext(int code);

// For an extension that makes the puck do something by itself. All on the app task.
// The home screen's pages in order, each bot's page by its bot's id ("": not a bot's page); and the one on screen.
std::vector<std::string> home_pages();
int home_page();
// Turns a dimmed or dark screen on as a touch would, without the glance at the levels: only with nothing going on
// (no conversation, no notice, not in standby). False: it didn't.
bool wake_quietly();
// A sound of the extension's own may play now: Sounds on, no conversation, the microphone closed, not asleep.
bool may_chime();
bool dozing();  // in light sleep (ext::has_sleep): the screen off, the puck doing as little as it can between ticks
// The settings' pages and the quick panel as they are now (after one of ext::toggles changed).
void refresh_settings_view();

// External sign-in flow driven through the same polling machinery as providers, for the setup page (external_link_status).
struct ExternalSignIn {
    std::string id, name;
    std::function<bool(provider::Link*)> begin;
    std::function<provider::LinkResult(provider::Link&, const std::function<bool()>&)> wait;
    std::function<void(provider::Link&)> done;
};

struct ExternalLinkStatus {
    std::string login = "idle";
    std::string url, code;
    std::string sync = "idle";
    std::string sync_msg;
};

bool start_external_login(ExternalSignIn flow, std::string* err = nullptr);
void cancel_external_login(const char* id);
void set_external_sync(const char* id, const char* state, const char* msg = "");
ExternalLinkStatus external_link_status(const char* id);

// Notifications and overlay control for extensions.
void notify_gate_changed();
void show_notice_overlay(const std::string& title, const std::string& body, const std::string& qr,
                         const std::string& reveal = "");
void hide_notice_overlay();
// What the setup page's QR is asked for: the page is told (GET /api/state "setup_intent": kind "signin" |
// "configure" | "buy", and the assistant's id as provider), and opens there. Page: nothing in particular.
enum class SetupFor : uint8_t { Page, SignIn, Configure, Buy };
// The setup page's QR, with its title and the line under it. Once what it was asked for is done (the gate's claims
// valid; the assistant allowed and set up, which the puck then uses), the QR goes by itself.
// only_if_awake: not over a dark screen or a conversation (for a QR nobody asked for). False: not shown.
bool show_setup_qr(SetupFor what, const std::string& provider_id, const std::string& title, const std::string& body,
                   bool only_if_awake = false);
// The setup hotspot's QR in place of the setup page's (SetupFor::Page), while that one is up: for an extension whose
// setup page can't be reached from the network the puck is on. The puck opens its hotspot, on Wi-Fi too, whose page
// adds a network without the internet; its QR stays until a tap puts it away, which closes the hotspot too (once no
// phone is on it), or until a network added there, which the puck moves to at once (net::join_from_setup), closes it.
// False: no such QR up, or no hotspot here.
bool show_hotspot_qr();
void show_busy_notice(bool on, const std::string& title = "", const std::string& body = "");
// The busy notice as a ring of steps (ui::show_steps), for work that is one step of a path the person walks elsewhere.
// show_busy_notice(false) takes it away.
void show_busy_steps(const ui::Steps& steps);
// A yes/no question on the screen, for an extension: a title ("Add puk-B21C?"), a line to read under it (a code to
// compare) and No and Yes (ui::show_question). It wakes the screen and stays until it is answered; a tap beside the
// buttons doesn't put it away. The answer goes to ext::on_answer(id, yes) on the app task, exactly once: No too when
// nobody answers within timeout_ms, at the top button, and when another notice takes the screen.
// owner_only: Yes is the owner's to give, so with the settings lock on it asks for the settings PIN first
// (doc/settings-lock.md). id: the extension's own, not 0.
// False: it can't be asked now (a conversation, standby, a keypad, another question, a notice that must stay): the
// extension asks again later.
bool ask(int id, const std::string& title, const std::string& body, bool owner_only = false, uint32_t timeout_ms = 60000);
void set_status_message(const std::string& text, uint32_t hide_ms = 0);
// An error on the home screen, saying what to do: it stays until the next touch or 8 s, where a hint keeps its time.
void show_error_message(const std::string& text);
void refresh_quick();
// Syncs the active assistant's roster again soon (an assistant whose name or picture changed over its own connection).
// Any task.
void request_sync();

// Whether a call with the assistant in use can be set up now, without a conversation: its voice session is opened as
// a tap would, with the mic closed, and hung up once it is ready (botlink::check_begin). For a setup page that says
// the puck works before anyone has talked to it. Blocking, up to timeout_ms; not from the app task.
struct CallCheck {
    bool ok = false;
    bool busy = false;      // not checked: a conversation is on or started meanwhile, or the puck is locked or in standby
    bool auth = false;      // the assistant's sign-in no longer works
    std::string error;      // short, for a person ("" when ok)
    uint32_t ms = 0;        // how long the call took to set up
    std::string assistant;  // its id
    std::string bot;        // the bot the call was with
};
// waiting(true) when it waits for the bots to sync first (no bot yet), waiting(false) once that wait is over.
CallCheck check_call(uint32_t timeout_ms = 20000, const std::function<void(bool)>& waiting = nullptr);

// Programmatic control & inspection.
struct StatusSnapshot {
    const char* phase = "idle";
    std::string bot;
    int screen = 0;
    bool call_open = false;
    size_t news_count = 0;
    bool bot_has_news = false;
    bool one_chief = false;
};

void apply_view(const std::string& provider_id, const std::string& mode, const std::vector<Bot>& roster);
void trigger_tap();
// The screen lock (doc/screen-lock.md), for the test console and the simulator's scripts: lock now (when a PIN is
// set), unlock without the PIN (whoever has the cable can reinstall the puck anyway), digits as typed on the keypad,
// and what shows: "no", "yes" (locked) or "confirm" (a PIN set on the setup page, to type on the puck).
void trigger_lock();
void trigger_unlock();
void trigger_pin(const std::string& pin);
void trigger_answer(bool yes);  // a question's Yes or No (app::ask), as a tap on its button
const char* lock_state();
// The settings lock (doc/settings-lock.md): "off", "guest" (locked for guests), "owner" (its PIN typed on the puck),
// "keypad" (asking for its PIN) or "confirm" (a PIN set on the setup page, to type on the puck).
const char* settings_lock_state();
void trigger_button();
void trigger_sleep();
void trigger_dim();  // the screen dims, as after two minutes without a touch (the simulator's scripts)
void trigger_action(ui::Action a);
void trigger_setup_qr();
// The bot shown speaks up on its own (a task's answer), for the simulator's scripts; with say, its reply starts too.
void trigger_speak_up(const std::string& say = "");
void mark_onboarding_seen();
bool apply_settings_json(const std::string& json);
bool select_bot_by_name(const std::string& name);
StatusSnapshot status_snapshot();
const char* phase_name();   // "idle", "listen", "think", "speak"
const char* screen_name();  // "on", "dim", "off"
const char* notice_name();  // "none", "setup", "update", "page", "steps", "question"

}  // namespace app
