#include "app.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "audio.h"
#include "board.h"
#include "botlink.h"
#include "bots.h"
#include "cJSON.h"
#include "crash.h"
#ifdef ESP_PLATFORM
#include "esp_app_desc.h"
#include "esp_system.h"
#endif
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ext.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "photos.h"
#include "provider.h"
#include "ring.h"
#include "screenlock.h"
#include "settings.h"
#include "settingslock.h"
#include "ui.h"

static const char* TAG = "app";

namespace {

// ------------------------------------------------------------------ types ---

enum class Phase { Idle, Listen, Think, Speak };
// Page: the setup page's QR (closed by a tap, or when what it was asked for is done: settle_setup_qr).
// Steps: the extension's steps (update_steps), in place of the setup QRs while it wants them.
enum class Notice { None, Setup, Busy, Page, Steps, Question };

struct Ev {
    enum Kind { Tap, LongPress, Page, Volume, Brightness, Save, Action, Setting, Call, NetState, Link, Roster, Assistant, Tutorial, PanelLabels, Ext, LockTouch, PinKey, Pin, Answer, Answered, Wake } kind;
    botlink::Event* bl = nullptr;
    std::vector<Bot>* roster = nullptr;
    provider::Provider* prov = nullptr;  // Roster: whose bots they are
    int i = 0;
    ui::Setting setting = ui::Setting::Volume;  // Setting: which one (its value in i)
    const std::function<void()>* fn = nullptr;
    SemaphoreHandle_t done = nullptr;
    std::string text;  // Pin: the 4 digits typed. Answered: "yes", or "" for no (the question's id in i)
};

struct Word {
    float off;  // weighted character offset of the word start
    std::string text;
};

// Each spoken sentence is its own TTS clip; the RSVP pill follows the clip that is playing.
struct Seg {
    uint32_t start, samples = 0;  // samples == 0 until the clip is fully queued
    std::vector<Word> words;
    float units = 0;
};

// One page in the home carousel: its provider, the bot/assistant it talks to, and its visual specification.
struct HomeEntry {
    provider::Provider* prov = nullptr;
    Bot bot;
    ui::PageSpec spec;
};

constexpr uint32_t LISTEN_FIRST_MS = 9000;
// The active provider talks to one chief (Jarvis HUD).
bool jarvis() { return provider::active().one_chief(); }
constexpr uint32_t LISTEN_FOLLOWUP_MS = 7000;
// A provider whose conversation stays open until you end it. Only nobody talking for this long ends it.
constexpr uint32_t CONVO_QUIET_MS = 120000;
bool open_convo() { return provider::active().caps().open_conversation; }
constexpr uint32_t DIM_MS = 120000;
constexpr uint32_t OFF_MS = 600000;  // screen off, when light sleep is set to never (settings light_sleep_min)

QueueHandle_t s_q;
TaskHandle_t s_task;

Bot s_bot;  // empty remote_id = no bots yet (placeholder page)
std::vector<HomeEntry> s_home;  // current home carousel pages, parallel to ui's pages
std::set<std::string> s_synced_providers;  // provider ids already synced this boot
std::string s_shown_view, s_shown_provider;  // what the UI was built for (all_views_key())

Phase s_phase = Phase::Idle;
float s_send_shown = -1;  // the sending progress last given to the screen (-1: not sending)
std::atomic<bool> s_call_open{false};  // a voice call is connected, as of the last app tick (read by net's radio timer)
// A conversation the person opened is on (ext::on_conversation): whether a reply played in it, whether it failed.
bool s_convo = false, s_convo_replied = false, s_convo_failed = false;
bool s_heard = false;
uint32_t s_listen_deadline = 0;
// Safety net: a turn that hears nothing from the bot for this long while thinking gives up. (On a call whose cancel
// could not be sent, a turn sat in Think for minutes; the call's own watchdog had been disarmed by the old reply.)
constexpr uint32_t THINK_QUIET_MS = 45000;
uint32_t s_think_at = 0;  // when the turn last heard from the bot while thinking
uint32_t s_listen_window = 0;  // length of the current listen window
std::string s_user_text;

std::atomic<bool> s_mic_open{false};
uint32_t s_turn = 0;
bool s_turn_done = false, s_spoke = false;
bool s_bye = false;       // the bot ended the call: go idle after this turn instead of listening again
bool s_bg_reply = false;  // the bot spoke up while an overlay was open: keep it open and don't follow up with listen
std::deque<Seg> s_segs;
uint64_t s_seg_word = 0;
std::vector<Bot>* s_pending_roster = nullptr;
provider::Provider* s_pending_prov = nullptr;  // whose bots s_pending_roster holds
bool s_sync_started = false;
std::atomic<bool> s_sync_wanted{false};  // app::request_sync(): sync the active assistant again
// Assistants whose bots wait for their sync (app task): a sign-in that signed in more than one. One sync runs at a time.
std::vector<provider::Provider*> s_sync_queue;

uint32_t s_layout_reset_at = 0, s_status_hide_at = 0;
// An error waits to be read: it stays until the next touch or ERROR_MS (s_error_at: when it came up; 0: none showing),
// where a hint that isn't one keeps its own few seconds.
constexpr uint32_t ERROR_MS = 8000;
uint32_t s_error_at = 0;
uint32_t s_last_touch = 0;
int s_dim = 0;
// The puck's light sleep (board::doze, audio::pause): s_dim is 2 meanwhile. A tap that woke it does nothing else.
bool s_dozing = false;
uint32_t s_doze_retry_at = 0, s_ignore_tap_until = 0;
uint32_t s_boot_down_at = 0;
bool s_boot_long = false;
// The top button held in a conversation: 1 s hangs up (s_boot_hung), showing the ring and fill from 300 ms; outside a
// conversation: setup takes 5 s on the screen, 2 s on the LED ring. Letting go once either
// shows cancels and does nothing else; a shorter press is board-specific (boot_press).
constexpr uint32_t BOOT_HOLD_SHOWN_MS = 300, BOOT_HANG_MS = 1000;
constexpr uint32_t BOOT_SETUP_SHOWN_MS = board::HAS_SCREEN ? 600 : 300;
constexpr uint32_t BOOT_SETUP_MS = board::HAS_SCREEN ? 5000 : 2000;
// The second press must begin within this window.
constexpr uint32_t BOOT_DBLCLICK_MS = 350;
bool s_boot_in_call = false, s_boot_hung = false;
uint32_t s_second_click_until = 0;  // double-click deadline; 0 = none
std::string s_last_agent_prov, s_last_agent_bot;
// Standby: the top (BOOT) button put it to sleep. Touches do nothing until the button wakes it again, so a hand in a
// pocket can't wake it or start a conversation (set_standby). Dimming after a while untouched is not standby: a tap
// still wakes it from that. Two black screens that wake differently: on the way in, the screen says so for
// STANDBY_CARD_MS before it goes dark (s_standby_dark_at: when it does; 0 once dark).
bool s_standby = false;
constexpr uint32_t STANDBY_CARD_MS = 900;
uint32_t s_standby_dark_at = 0;
// The microphone off. One mute: the quick panel's Mute, the call's and the top button's press in a conversation turn
// the same one off and on, and it stays off, from one conversation to the next, until one of them turns it back on
// (the home screen shows it). Not kept across restarts. A tap still starts a conversation, the call's Mute lit (a tap
// on it to talk); in a conversation nothing goes up, but the call stays on, waiting as long as an open conversation
// does (CONVO_QUIET_MS), until the Hang up button or Mute again.
bool s_muted = false;
Notice s_notice = Notice::None;
// The screen lock (doc/screen-lock.md; screenlock.h holds the PIN): locked, the keypad is over everything and only it
// and the top button do anything. It locks once the screen has been off for the lock's "Lock after" (s_off_at: when
// it went off; 0 while it's on), and at start.
bool s_locked = false;
uint32_t s_off_at = 0;
// A PIN chosen on the setup page while the lock was off waits to be typed on the puck (screenlock::pending_ms): the
// keypad shows for it, and only the PIN typed there turns the lock on. The top button cancels it.
bool s_confirming = false;
// The settings lock (doc/settings-lock.md; settingslock.h holds the PIN): the puck keeps talking, and only the owner
// changes it. The settings PIN typed on the keypad (s_sl_keypad: opened by the top button held 5 s, or by a
// question's Yes) opens the puck as if unlocked (s_owner_open) until the screen dims, then it's locked for guests
// again by itself; s_sl_then: what opens after the PIN. A PIN set on the setup page waits to be typed on the puck
// (s_sl_confirming).
enum class AfterPin { SetupQr, Question };
bool s_sl_keypad = false, s_sl_confirming = false, s_owner_open = false;
AfterPin s_sl_then = AfterPin::SetupQr;
bool s_wifi_only = false;  // the settings opened as the guests' Wi-Fi page alone (Action::Wifi)
bool keypad_up() { return s_locked || s_confirming || s_sl_keypad || s_sl_confirming; }  // only the keypad and the top button
// The settings lock is on and its PIN wasn't typed: what a guest gets.
bool guest() { return ext::has_device_controls() && settingslock::on() && !s_owner_open; }

uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

// QR screens (notices, the setup page's QR) use the normal brightness too: dimming them was tried and the user
// preferred it off.
int screen_brightness() { return settings::get().brightness; }

void apply_brightness() {
    if (s_dim == 0) board::set_brightness(screen_brightness());
}

template <typename F>
void with_ui(F&& f) {
    board::LvLock lk;
    f();
}

void post(Ev* e) {
    if (xQueueSend(s_q, &e, pdMS_TO_TICKS(50)) != pdTRUE) {
        delete e->bl;
        delete e->roster;
        delete e;
    }
}

Ev s_wake_ev{Ev::Wake};

void
#ifdef ESP_PLATFORM
    IRAM_ATTR
#endif
    on_wake_isr() {
    Ev* e = &s_wake_ev;
#ifdef ESP_PLATFORM
    BaseType_t woken = pdFALSE;
    if (s_q) xQueueSendFromISR(s_q, &e, &woken);
    if (woken) portYIELD_FROM_ISR();
#else
    if (s_q) xQueueSend(s_q, &e, 0);
#endif
}

bool have_bot() { return !s_bot.remote_id.empty(); }

void mic_sink(const int16_t* pcm, size_t n, void*) {
    if (s_mic_open.load()) botlink::feed(pcm, n);
}

// ------------------------------------------------------------------ RSVP ---

void build_words(const std::string& text, std::vector<Word>* words, float* units_out) {
    words->clear();
    float units = 0;
    std::string cur;
    float cur_off = 0;
    for (size_t i = 0; i < text.size(); i++) {
        unsigned char c = (unsigned char)text[i];
        const bool space = c == ' ' || c == '\n' || c == '\t';
        if (space) {
            if (!cur.empty()) words->push_back({cur_off, cur});
            cur.clear();
        } else {
            if (cur.empty()) cur_off = units;
            cur += (char)c;
        }
        if ((c & 0xC0) != 0x80) units += 1;  // count code points, not UTF-8 bytes
        if (c == ',' || c == ';' || c == ':') units += 2;
        if (c == '.' || c == '!' || c == '?') units += 4;
    }
    if (!cur.empty()) words->push_back({cur_off, cur});
    *units_out = units;
}

float speech_speed() {
    float sp = s_bot.voice_speed > 0 ? s_bot.voice_speed : settings::get().speed;
    return std::clamp(sp, 0.7f, 1.5f);
}

// Find the clip that is playing now and its current word.
void update_rsvp() {
    if (!s_turn || s_phase != Phase::Speak) return;
    const uint32_t played = audio::played();
    while (s_segs.size() > 1 && (int32_t)(played - s_segs[1].start) >= 0) s_segs.pop_front();
    uint64_t key = 0;
    std::string w;
    if (!s_segs.empty()) {
        const Seg& s = s_segs.front();
        const int32_t p = (int32_t)(played - s.start);
        if (p > 0 && !(s.samples && (uint32_t)p >= s.samples)) {
            float spc = audio::RATE / (15.0f * speech_speed());
            if (s.samples && s.units > 0) spc = s.samples / s.units;
            const float pos = p / spc;
            int idx = -1;
            for (int i = 0; i < (int)s.words.size(); i++) {
                if (s.words[i].off <= pos) idx = i;
                else break;
            }
            if (idx >= 0) {
                key = ((uint64_t)s.start << 32) | (uint32_t)(idx + 1);
                w = s.words[idx].text;
            }
        }
    }
    if (key != s_seg_word) {
        s_seg_word = key;
        with_ui([&] { ui::pill_word(w); });
    }
}

// ----------------------------------------------------------------- flow ---

void set_status(const std::string& s, uint32_t hide_after_ms = 0) {
    with_ui([&] { ui::set_status(s); });
    s_status_hide_at = hide_after_ms ? now_ms() + hide_after_ms : 0;
    s_error_at = 0;
}

// The short sounds, with the setting Sounds on: never over the bot's voice, nor into an open microphone, which
// would take them for speech (the chime that starts a conversation plays before it opens: start_listen).
void sound(audio::Earcon e) {
    if (!settings::get().sounds || s_phase == Phase::Speak || audio::capturing() || s_dozing) return;
    audio::earcon(e);
}

// --------------------------------------------------------- the screen's rest ---
// On the cable an extension may keep the screen dim for a while instead of dark (ext::rest_dim_begin).
constexpr int REST_DIM_BRIGHTNESS = 10;
bool s_rest_dim = false;
uint32_t s_rest_dim_ms = 0;
int s_shown = 0;  // the page on screen, as on_page last said

// Without a screen the ring says what the screen would (ui::set_ring_dot and the rest): a moment's result, two
// blinks (ui::ring_blink).
void ring_blink(ring::Blink b) {
    if (!board::HAS_SCREEN) with_ui([b] { ui::ring_blink(b); });
}

// The call being connected, from the press that starts it until it can hear you, fails or ends (tick): the ring's
// blue dot runs meanwhile.
bool s_ring_connecting = false;
void ring_connecting(bool on) {
    if (board::HAS_SCREEN || on == s_ring_connecting) return;
    s_ring_connecting = on;
    with_ui([on] { ui::set_ring_connecting(on); });
}

// After a power-on, not a restart (an update, a crash, the setup page's): the puk says it's ready once.
bool powered_on() {
#ifdef ESP_PLATFORM
    return esp_reset_reason() == ESP_RST_POWERON;
#else
    return true;
#endif
}

// An error, saying what to do about it: until the next touch or ERROR_MS (tick). Two low notes with it, and without
// a screen two red blinks of the ring.
void show_error(const std::string& s) {
    set_status(s, ERROR_MS);
    s_error_at = now_ms();
    sound(audio::Earcon::Error);
    ring_blink(ring::Blink::Refused);
}

// A press that can't work yet, which a screen only answers with a hint ("Connecting to Wi-Fi…"): without one, the
// ring and the speaker say no as for an error, and the dot keeps saying why.
void refuse_unseen() {
    if (board::HAS_SCREEN) return;
    sound(audio::Earcon::Error);
    ring_blink(ring::Blink::Refused);
}

std::vector<std::string> s_news;  // bots with a task answer waiting (botlink::news), refreshed by tick()

bool has_news(const Bot& b) {
    return !b.remote_id.empty() && std::find(s_news.begin(), s_news.end(), b.remote_id) != s_news.end();
}

// Optional access gate for assistant p (always allowed in standalone builds). None in safe mode (crash.h).
bool allowed(provider::Provider& p) { return !crash::safe_mode() && ext::gate_allows(p.id()); }

constexpr const char* SAFE_MODE_HINT = "Restarted after crashing. Assistants are off until the next restart";

// The way to assistant p, which isn't allowed: what the access gate asks for, or why there is none in safe mode.
void show_locked(provider::Provider& p) {
    if (crash::safe_mode()) show_error(SAFE_MODE_HINT);
    else ext::gate_show_locked(p);
}

// The assistant to use in p's place, or nullptr: p stays. One that is set up stays (when it isn't allowed, its way
// is shown: show_locked). One that isn't gives way to one that is allowed and set up (the build's first such), so the
// puck doesn't keep an assistant it can't call over one it can; and, when p isn't allowed either, to the build's
// first allowed one.
provider::Provider* in_place_of(provider::Provider& p) {
    if (p.linked()) return nullptr;
    for (provider::Provider* q : provider::all())
        if (q != &p && allowed(*q) && q->linked()) return q;
    if (allowed(p)) return nullptr;
    for (provider::Provider* q : provider::all())
        if (allowed(*q)) return q;
    return nullptr;
}

// A puck with more than one assistant in its build and none signed in yet: the first tap chooses one.
bool choose_first() {
    const auto all = provider::all();
    if (all.size() < 2) return false;
    for (provider::Provider* p : all)
        if (p->linked()) return false;
    return true;
}

// Status under the avatar while idle: a sign-in hint on the placeholder page, an answer waiting, else nothing.
std::string idle_hint() {
    if (have_bot()) return std::string();  // an answer waiting shows as a dot on the page, no text
    provider::Provider& p = provider::active();
    if (crash::safe_mode()) return SAFE_MODE_HINT;
    if (!allowed(p)) return ext::gate_idle_hint();
    if (p.linked()) return "No bots yet";
    return choose_first() ? std::string("Tap to choose your assistant") : std::string("Tap to set up ") + p.name();
}

// Without a screen, the ring's dot when nothing else shows (ui::set_ring_dot): stopped after a crash; set me up or
// sign in, where the screen would show a hint while idle; else ready. (No Wi-Fi the ring knows from the levels.)
void update_ring_dot() {
    if (board::HAS_SCREEN) return;
    static int shown = -1;
    const ring::Dot d = crash::safe_mode()       ? ring::Dot::Fault
                        : idle_hint().empty()    ? ring::Dot::Ready
                                                 : ring::Dot::NeedsSetup;
    if ((int)d == shown) return;
    shown = (int)d;
    with_ui([d] { ui::set_ring_dot(d); });
}

// Without a screen, the first time the puk is online after a power-on: three rising notes, with the setting Sounds.
void ready_notes() {
    static bool done = false;
    if (board::HAS_SCREEN || done) return;
    done = true;
    if (powered_on()) sound(audio::Earcon::Full);
}

// Signed in to provider p, for switching assistants.
bool linked(provider::Provider& p) {
    if (ext::force_all_linked() || ext::force_linked(p.id())) return true;
    return p.linked();
}

// Signed in to provider p for inclusion in the home carousel (ignores force_all_linked so single-provider UI
// flows that only spoof the assistant chooser keep their active provider's pages).
bool home_linked(provider::Provider& p) {
    return p.linked() || ext::force_linked(p.id());
}

std::string all_views_key() {
    std::string k;
    for (provider::Provider* p : provider::by_name()) {
        k += p->id();
        k += allowed(*p) ? ":1:" : ":0:";
        k += home_linked(*p) ? "1:" : "0:";
        k += p->view_key();
        k += ';';
    }
    return k;
}

// Brings saved custom pictures near center_idx into memory from flash (up to photos::MAX_SHOWN) so neighboring
// providers show their pictures immediately on swipe without waiting for a network sync.
void load_home_photos(int center_idx) {
    const int n = (int)s_home.size();
    if (n == 0) return;
    center_idx = std::clamp(center_idx, 0, n - 1);
    std::set<std::string> seen;
    int loaded = 0;
    auto try_idx = [&](int i) {
        for (const ui::PageMember& m : s_home[i].spec.members) {
            if (loaded >= photos::MAX_SHOWN) return;
            if (m.photo_id.empty() || !seen.insert(m.photo_id).second) continue;
            if (photos::show_saved(m.photo_id)) loaded++;
        }
    };
    try_idx(center_idx);
    for (int d = 1; d <= n / 2 && loaded < photos::MAX_SHOWN; d++) {
        try_idx((center_idx + d) % n);
        if (d < n - d && loaded < photos::MAX_SHOWN) try_idx((center_idx - d + n) % n);
    }
}

void append_provider_pages(provider::Provider& p, bool fallback, std::vector<HomeEntry>* out) {
    std::vector<Bot> loaded;
    const std::vector<Bot>& roster = (&p == &provider::active()) ? bots::all() : (loaded = bots::load_for(p.roster_key()));
    auto find_in = [&](const std::string& id) -> const Bot* {
        for (const Bot& b : roster)
            if (b.id == id) return &b;
        return nullptr;
    };

    const ui::Scene sc = p.scene();
    if (sc == ui::Scene::Jarvis) {
        const Bot* chief = find_in(p.chief());
        if (!chief && !roster.empty()) chief = &roster[0];
        if (!chief && !fallback) return;
        HomeEntry e;
        e.prov = &p;
        if (chief) e.bot = *chief;
        e.spec.scene = ui::Scene::Jarvis;
        e.spec.name = p.name();
        e.spec.id = e.bot.remote_id;
        out->push_back(std::move(e));
        return;
    }
    if (sc == ui::Scene::Custom) {
        HomeEntry e;
        e.prov = &p;
        if (!roster.empty()) {
            e.bot = roster[0];
        } else {
            e.bot.id = p.id();
            e.bot.remote_id = p.id();
            e.bot.name = p.name();
        }
        e.spec.scene = ui::Scene::Custom;
        e.spec.custom = p.custom_scene();
        e.spec.name = p.name();
        e.spec.id = e.bot.remote_id;
        out->push_back(std::move(e));
        return;
    }

    const ui::PageStyle style = p.page_style();
    const ext::PageRenderer* renderer = nullptr;
    if (style == ui::PageStyle::Custom) {
        renderer = p.page_renderer();
        if (!renderer) renderer = ext::custom_page_renderer();
    }
    size_t added = 0;
    for (const Bot& b : roster) {
        if (b.hidden) continue;
        HomeEntry e;
        e.prov = &p;
        e.bot = b;
        e.spec.scene = ui::Scene::Bots;
        e.spec.style = style;
        e.spec.renderer = renderer;
        e.spec.name = b.name;
        e.spec.color = b.color;
        e.spec.id = b.remote_id;
        if (!b.members.empty()) {
            for (const auto& id : b.members) {
                const Bot* m = find_in(id);
                if (m && e.spec.members.size() < 2)
                    e.spec.members.push_back({m->shape, m->color, m->tilt, m->remote_id});
            }
            if (e.spec.members.size() < 2) e.spec.members = {{b.shape, b.color, b.tilt, b.remote_id}};
        } else {
            e.spec.members.push_back({b.shape, b.color, b.tilt, b.remote_id});
        }
        out->push_back(std::move(e));
        added++;
    }
    if (added == 0 && !p.caps().many_assistants) {
        HomeEntry e;
        e.prov = &p;
        e.bot.id = p.id();
        e.bot.remote_id = p.id();
        e.bot.name = p.name();
        e.spec.scene = ui::Scene::Bots;
        e.spec.style = style;
        e.spec.renderer = renderer;
        e.spec.name = p.name();
        e.spec.color = 0x777777;
        e.spec.id = e.bot.remote_id;
        e.spec.members.push_back({Shape::Circle, 0x777777, 0.0f, e.bot.remote_id});
        out->push_back(std::move(e));
        return;
    }
    if (added == 0 && fallback) {
        HomeEntry e;
        e.prov = &p;
        e.spec.scene = ui::Scene::Bots;
        e.spec.style = style;
        e.spec.renderer = renderer;
        e.spec.color = 0x777777;
        e.spec.members.push_back({Shape::Circle, 0x777777, 0.0f, ""});
        out->push_back(std::move(e));
    }
}

// How assistant p shows where one is chosen, and so what picking it does (pick_assistant).
ui::AssistantState state_of(provider::Provider& p) {
    if (!allowed(p)) return ui::AssistantState::Unavailable;
    return linked(p) ? ui::AssistantState::Active : ui::AssistantState::Available;
}

// The assistants where one is chosen (the chooser, the settings' Assistant page), in provider::by_name()'s order:
// each one allowed, each one the access gate still offers to get (ext::gate_offers), and the one in use.
std::vector<provider::Provider*> choosable() {
    std::vector<provider::Provider*> out;
    for (provider::Provider* p : provider::by_name()) {
        if (allowed(*p) || ext::gate_offers(p->id()) || p == &provider::active()) out.push_back(p);
    }
    return out;
}

// The assistant chooser: each one there is to choose (choosable) with its state, the active one marked (on_assistant
// picks one).
void choose_assistant(const char* title) {
    const auto all = choosable();
    std::vector<std::string> names;
    std::vector<ui::AssistantState> states;
    int current = 0;
    for (size_t i = 0; i < all.size(); i++) {
        names.push_back(all[i]->name());
        states.push_back(state_of(*all[i]));
        if (all[i] == &provider::active()) current = (int)i;
    }
    with_ui([&] { ui::show_assistants(title, names, states, current); });
}

// The settings' pages (ui::set_settings), and what their lists' choices stand for: the light sleep's minutes, the
// voices' ids and the setting they go in. (The assistants' are choosable()'s indexes.)
std::vector<int> s_sleep_mins;
std::vector<std::string> s_wifi_names;  // the Wi-Fi page's networks, as shown (ui::SettingsView::networks)
std::vector<std::string> s_voice_ids;
std::string s_voice_key;

// The active provider's voice (provider::Field::voice) while the setup page would show it, with its choices there:
// the field's own, then the roster's or the account's. Its "" choice (the account's own) is "As in <provider>" on
// the puck, whose drum has no room for the setup page's longer words. False: no Voice page.
bool voice_choices(std::vector<std::string>* names, int* chosen) {
    provider::Provider& p = provider::active();
    s_voice_key.clear();
    s_voice_ids.clear();
    for (const provider::Field& f : p.fields()) {
        if (!f.voice || f.type != "select") continue;
        if (!f.show_key.empty() && p.setting(f.show_key) != f.show_value) return false;
        std::vector<std::pair<std::string, std::string>> opts = f.options;
        if (f.options_from == "bots") {
            for (const Bot& b : bots::all()) opts.push_back({b.id, b.name});
        } else if (f.options_from.rfind("account:", 0) == 0) {
            if (cJSON* extra = cJSON_Parse(p.link_extra_json().c_str())) {
                const cJSON* list = cJSON_GetObjectItemCaseSensitive(extra, f.options_from.c_str() + 8);
                const cJSON* it = nullptr;
                cJSON_ArrayForEach(it, list) {
                    const cJSON* id = cJSON_GetObjectItemCaseSensitive(it, "id");
                    const cJSON* name = cJSON_GetObjectItemCaseSensitive(it, "name");
                    if (cJSON_IsString(id) && cJSON_IsString(name)) opts.push_back({id->valuestring, name->valuestring});
                }
                cJSON_Delete(extra);
            }
        }
        if (opts.size() < 2) return false;  // nothing to choose from (an account's list not read yet)
        const std::string cur = p.setting(f.key);
        names->clear();
        *chosen = 0;
        for (const auto& [id, name] : opts) {
            if (id == cur) *chosen = (int)names->size();
            names->push_back(id.empty() ? std::string("As in ") + p.name() : name);
            s_voice_ids.push_back(id);
        }
        s_voice_key = f.key;
        return true;
    }
    return false;
}

std::string sleep_name(int min) {
    if (min == 0) return "Never";
    if (min % 60) return std::to_string(min) + " min";
    return min == 60 ? std::string("1 hour") : std::to_string(min / 60) + " hours";
}

// The About page's lines (ui::SettingsView::about): the build's name, then from the firmware's version its release
// ("Version 1.4.2"; "Dev build" without one), its commit and the day it was built ("bb11393 · 2026-12-09"). A
// release's version is its tag and commit ("1.4.2-bb11393"), a dev build's its commit alone, and a developer's git
// describe ("v1.4.2-3-gbb11393-dirty", "bb11393-dirty").
void about_lines(std::string* out) {
#ifdef ESP_PLATFORM
    const esp_app_desc_t* app = esp_app_get_description();
    std::string v = app->version;
    const char* date = app->date;
#else
    // The simulator: no firmware build of its own to date, and a date would change its pictures (the UI flows') daily.
    std::string v = "sim";
    const char* date = "Simulator";
#endif
    if (!v.empty() && v[0] == 'v') v.erase(0, 1);
    int major, minor, patch, n = 0;
    std::string release;
    if (std::sscanf(v.c_str(), "%d.%d.%d%n", &major, &minor, &patch, &n) == 3) {
        release = v.substr(0, n);
        v.erase(0, n);
    }
    const auto hex = [](const std::string& s) {
        return s.size() >= 7 && std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit((unsigned char)c); });
    };
    std::string sha;
    bool dirty = false;
    for (size_t at = 0; at <= v.size();) {
        size_t end = v.find('-', at);
        if (end == std::string::npos) end = v.size();
        const std::string part = v.substr(at, end - at);
        if (part == "dirty") dirty = true;
        else if (sha.empty() && part.size() > 1 && part[0] == 'g' && hex(part.substr(1))) sha = part.substr(1, 7);
        else if (sha.empty() && hex(part)) sha = part.substr(0, 7);
        at = end + 1;
    }
    if (dirty && !sha.empty()) sha += "-dirty";
    // "Dec  9 2026", as __DATE__ has it: 2026-12-09.
    static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {}, day_s[40];  // room for any year and day the compiler can't rule out
    int day = 0, year = 0;
    const char* m = std::sscanf(date, "%3s %d %d", mon, &day, &year) == 3 ? std::strstr(MONTHS, mon) : nullptr;
    if (m && (m - MONTHS) % 3 == 0) std::snprintf(day_s, sizeof day_s, "%04d-%02d-%02d", year, (int)(m - MONTHS) / 3 + 1, day);
    else std::snprintf(day_s, sizeof day_s, "%s", date);
    out[0] = ext::product_name();
    out[1] = release.empty() ? "Dev build" : "Version " + release;
    out[2] = sha.empty() ? day_s : sha + " \xC2\xB7 " + day_s;
    out[3] = ext::about_device();
}

// The pages there are and what they hold, as the setup page offers them: the same settings, the same choices.
// Built when they open and when what they show changes (a setting, the bots and their voices, the network joined),
// not with each second's levels.
void update_settings_view() {
    const Settings& st = settings::get();
    const bool dev = ext::has_device_controls();
    ui::SettingsView v;
    using S = ui::Setting;
    const auto all = choosable();
    v.speed = (int)std::lround(st.speed * 100);
    v.words = st.show_words;
    v.interrupt = st.talk_over;
    if (dev) {
        v.volume = st.volume;
        v.brightness = st.brightness;
        v.text_size = st.text_size;
        v.network = net::connected() ? net::ssid() : "";
        v.networks = s_wifi_names = net::networks();
        v.pages = {S::Volume, S::Brightness, S::TextSize};
    }
    v.pages.push_back(S::Speed);
    if (all.size() >= 2 && ext::gate_claims_valid()) {
        v.pages.push_back(S::Assistant);
        for (size_t i = 0; i < all.size(); i++) {
            v.assistants.push_back(all[i]->name());
            v.assistants_state.push_back(state_of(*all[i]));
            if (all[i] == &provider::active()) v.assistant = (int)i;
        }
    }
    if (dev) {
        v.pages.push_back(S::Wifi);
        v.pages.push_back(S::Sleep);
        s_sleep_mins = {5, 10, 15, 30, 60, 0};  // the setup page's, with a value it set otherwise in its place
        if (std::find(s_sleep_mins.begin(), s_sleep_mins.end(), st.light_sleep_min) == s_sleep_mins.end())
            s_sleep_mins.insert(st.light_sleep_min ? std::upper_bound(s_sleep_mins.begin(), s_sleep_mins.end() - 1, st.light_sleep_min)
                                                   : s_sleep_mins.end(),
                                st.light_sleep_min);
        for (size_t i = 0; i < s_sleep_mins.size(); i++) {
            v.sleep.push_back(sleep_name(s_sleep_mins[i]));
            if (s_sleep_mins[i] == st.light_sleep_min) v.sleep_at = (int)i;
        }
    }
    if (provider::active().scene() == ui::Scene::Bots) v.pages.push_back(S::Words);
    if (dev) v.pages.push_back(S::Interrupt);
    v.sounds = st.sounds;
    if (dev) v.pages.push_back(S::Sounds);
    if (dev) {  // an extension's own on/off settings
        ext::Toggle own[ext::TOGGLES_MAX];
        ext::toggles(own);
        for (int i = 0; i < ext::TOGGLES_MAX; i++) {
            if (!own[i].title || !*own[i].title) continue;
            v.toggles[i] = {own[i].title, own[i].icon, own[i].on};
            v.pages.push_back((S)((int)S::Toggle1 + i));
        }
    }
    // The provider's voice, as its setup-page field offers it.
    if (voice_choices(&v.voices, &v.voice)) v.pages.push_back(S::Voice);
    if (dev) {
        v.pages.push_back(S::SetupPage);
        if (ext::gate_enabled()) {
            v.pages.push_back(S::Extra);
            v.extra_title = ext::gate_setting_title();
            v.extra_button = ext::gate_setting_button();
            v.extra_subtitle = ext::gate_account_name();
        }
        v.pages.push_back(S::Tutorial);  // its card, again
        v.pages.push_back(S::About);
        about_lines(v.about);
        v.pages.push_back(S::Restart);
    }
    if (s_wifi_only) v.pages = {S::Wifi};  // a guest's Wi-Fi page (settings lock, guests can change the Wi-Fi)
    with_ui([&] { ui::set_settings(v); });  // a no-op unless something changed
}

// What the quick panel shows (ui::set_quick), told when it changed: the levels' check each second finds the network
// joined and an assistant signed in or out; the rest the app changes itself. True if it changed.
bool update_quick() {
    static ui::Quick shown;
    static bool told = false;
    ui::Quick q;
    q.network = net::connected() ? net::ssid() : "";
    q.assistant = provider::active().name();  // as one word, to fit its button ("Grok Bot" -> "GrokBot")
    q.assistant.erase(std::remove(q.assistant.begin(), q.assistant.end(), ' '), q.assistant.end());
    q.switchable = choosable().size() >= 2 && ext::gate_claims_valid();
    q.muted = s_muted;
    if (ext::has_device_controls()) {
        q.volume = settings::get().volume;
        q.brightness = settings::get().brightness;
    } else {
        q.setup = false;
    }
    if (guest()) {  // Mute, the levels and the arcs; Wi-Fi when guests can change it (doc/settings-lock.md)
        q.locked = true;
        q.setup = false;
        q.switchable = false;
        q.wifi = settingslock::guest_wifi();
    }
    q.arc_labels = !(settings::get().seen & settings::SEEN_PANEL_LABELS);
    if (told && q == shown) return false;
    told = true;
    shown = q;
    with_ui([&] { ui::set_quick(q); });
    return true;
}

void stop_turn() {
    s_mic_open = false;
    if (s_turn) botlink::cancel();
    s_turn = 0;
    s_turn_done = s_spoke = false;
    s_bye = false;
    s_bg_reply = false;
    s_segs.clear();
    s_seg_word = 0;
}

void go_idle() {
    s_second_click_until = 0;
    audio::set_capture(false);
    stop_turn();
    // The conversation is over: hang up an open call.
    if (open_convo()) botlink::hang_up();
    s_phase = Phase::Idle;
    s_send_shown = -1;
    with_ui([&] {
        ui::set_reply_stop(false);
        ui::set_sending(-1);
        ui::set_face(ui::Face::Idle);
        ui::set_status("");
        ui::pill_show(false);
    });
    s_layout_reset_at = now_ms() + 5000;
}

void reset_view() {
    s_layout_reset_at = s_status_hide_at = s_error_at = 0;
    update_ring_dot();
    const std::string hint = idle_hint();
    with_ui([&] {
        ui::set_layout(ui::Layout::Brief);
        ui::set_face(ui::Face::Idle);
        ui::set_status(hint);
        ui::set_user_text("", false);
        ui::pill_show(false);
    });
}

void show_listening(bool first) {
    s_phase = Phase::Listen;
    s_heard = false;
    s_listen_window = open_convo() || s_muted ? CONVO_QUIET_MS : first ? LISTEN_FIRST_MS : LISTEN_FOLLOWUP_MS;
    s_listen_deadline = now_ms() + s_listen_window;
    s_layout_reset_at = 0;
    s_user_text.clear();
    s_send_shown = -1;
    // Move the screen into conversation right away, before audio::resume() (waking codecs from standby) and call setup.
    with_ui([&] {
        ui::set_reply_stop(false);
        ui::set_sending(-1);
        ui::set_layout(ui::Layout::Convo);
        ui::set_face(ui::Face::Listen);
        ui::set_status("");
        ui::set_user_text("", false);
        ui::pill_show(false);  // the word pill only shows while the bot speaks
    });
}

// first: a new conversation (chime, fresh pill).
void start_listen(bool first) {
    show_listening(first);
    // Whatever is still in the speaker belongs to a turn that is over (a call dropped mid-reply plays out its last
    // seconds): stop it, or the mic hears the puck itself and the bot answers its own words.
    audio::flush();
    if (first) audio::earcon(audio::Earcon::Start);  // "I'm listening": whatever the setting Sounds
    stop_turn();
    s_turn = botlink::start(s_bot);
    s_mic_open = !s_muted;
    audio::set_capture(!s_muted);
}

// Talk-over (audio::duplex(): the mic has the puck's own voice taken out): on a voice call the mic stays open while
// the bot thinks and speaks, and talking over it interrupts it (botlink::Event::Interrupted), as in the Grok Bot app.
// The classic path has none: its mic closes, and a tap interrupts.
bool talk_over() { return audio::duplex() && botlink::voice_call() && !s_muted; }

void to_think() {
    if (!talk_over()) {
        audio::set_capture(false);
        s_mic_open = false;
    }
    s_phase = Phase::Think;
    s_think_at = now_ms();
    s_send_shown = -1;
    with_ui([] {
        ui::set_sending(-1);
        ui::set_face(ui::Face::Think);  // the dots, if sending showed them, start pulsing
    });
}

void use_assistant(provider::Provider& p);
bool wake_screen(bool glance = true);

// ---------------------------------------------- the setup page's QR ---

// A question an extension asked (app::ask), until it is answered: its id (0: none), whether its Yes is the owner's
// alone, and when nobody answering counts as No.
int s_question = 0;
bool s_question_owner = false;
uint32_t s_question_until = 0;

// The question is over. Its answer reaches the extension through the app's queue, not from here: this also runs under
// the LVGL lock, when another notice takes the screen.
void question_over(bool yes) {
    if (!s_question) return;
    Ev* e = new Ev{Ev::Answered};
    e->i = s_question;
    e->text = yes ? "yes" : "";
    s_question = 0;
    post(e);
}

// Any other notice, and none: the setup page's QR is gone, and a question is answered No. Under the LVGL lock, as ui's.
void show_notice(const std::string& title, const std::string& body, const std::string& qr, const std::string& reveal = "",
                 bool over_lock = false, const std::string& hint = "") {
    ext::setup_qr_hide();
    question_over(false);
    ui::show_notice(title, body, qr, reveal, over_lock, hint);
}
void hide_notice() {
    ext::setup_qr_hide();
    question_over(false);
    ui::hide_notice();
}

void show_page_qr(const std::string& title, const std::string& body, const std::string& url, const std::string& reveal) {
    question_over(false);
    if (ext::setup_qr_show(title, body, url, reveal)) return;
    with_ui([&] { ui::show_notice(title, body, url, reveal); });
}

void set_up(provider::Provider& p);

// Turns run on the provider's voice calls. (For Grok Bot the xAI key is optional: it only adds the classic
// fallback.)
bool preflight() {
    if (!net::connected()) {
        if (net::setup_mode()) show_error("Finish Wi-Fi setup first");
        else set_status("Connecting to Wi-Fi…", 3000);
        if (!net::setup_mode()) refuse_unseen();
        return false;
    }
    if (provider::Provider* other = in_place_of(provider::active())) use_assistant(*other);
    provider::Provider& p = provider::active();
    if (guest() && (!allowed(p) || !p.linked())) {  // a sign-in is the owner's (doc/settings-lock.md)
        show_error("This agent isn't available. Ask the puk's owner");
        return false;
    }
    if (!allowed(p)) {
        show_locked(p);
        return false;
    }
    if (!p.linked()) {
        // None set up yet: pick the assistant first. Its setup is on the setup page, as every assistant's.
        if (ext::has_device_controls() && choose_first()) choose_assistant("Choose your assistant");
        else set_up(p);
        return false;
    }
    if (!have_bot()) {
        show_error(p.no_assistant_hint());
        return false;
    }
    return true;
}

// A tap while the bot thinks or speaks: stop it and listen (chime), for the next thing the person says.
void interrupt() {
    stop_turn();
    audio::flush();
    start_listen(true);
}

void end_turn() {
    ESP_LOGI(TAG, "turn finished (reply played out)");
    bool overlay = false;
    if (!s_bye && !s_bg_reply) with_ui([&] { overlay = ui::overlay_shown(); });
    if (s_bye || s_bg_reply || overlay) {  // the bot said goodbye, or replied behind an overlay
        const bool bye = s_bye;
        go_idle();
        if (bye) sound(audio::Earcon::End);
        return;
    }
    start_listen(false);  // keep listening for a follow-up
}

void pick_bot(int idx) {
    if (s_home.empty()) {
        s_bot = Bot{};
        return;
    }
    idx = std::clamp(idx, 0, (int)s_home.size() - 1);
    const HomeEntry& e = s_home[idx];
    s_bot = e.bot;
    if (e.prov && !s_bot.remote_id.empty()) s_bot.voice = e.prov->voice(s_bot);
}

void select_bot(int idx) {
    pick_bot(idx);
    botlink::set_viewing(s_bot.remote_id);  // task answers for other bots wait for their page (a dot meanwhile)
}

// A conversation failed: the error, and under it "Tap to retry" (a tap starts it again), unless retrying can't help
// (a sign-in that has to be done again: retry false) or the message already says what to do ("try again").
void fail(const char* msg, bool retry = true) {
    ESP_LOGW(TAG, "%s", msg);
    if (s_convo && !s_convo_replied) s_convo_failed = true;
    go_idle();
    reset_view();
    show_error(retry && !strstr(msg, "again") ? std::string(msg) + "\nTap to retry" : std::string(msg));
}

// --------------------------------------------------------------- notices ---

void update_steps();

void refresh_notice() {
    if (s_notice == Notice::Steps) return;  // they stand in for the setup QRs (update_steps)
    // A busy screen stays until whoever put it up takes it down (show_busy_notice(false)): the setup QR waits under it,
    // and comes when it goes, if setup mode is still on.
    if (s_notice == Notice::Busy) return;
    Notice want = Notice::None;
    // The hotspot's QR: offline in setup mode; on Wi-Fi, while it is up (joined meanwhile, or asked for there:
    // app::show_hotspot_qr), until a tap puts it away or the hotspot closes.
    if (net::setup_mode() && (!net::connected() || s_notice == Notice::Setup)) want = Notice::Setup;
    if (want == Notice::None && s_notice == Notice::Page) return;  // closed by a tap, or settled
    if (want == Notice::None && s_notice == Notice::Question) return;  // until it is answered
    if (want == Notice::None) {
        if (s_notice != Notice::None) with_ui([] { hide_notice(); });  // the hotspot's too, once it closed
        s_notice = Notice::None;
        apply_brightness();
        return;
    }
    // The extension's steps stand in for the setup QRs: a setup someone drives already has them, without the QR first.
    update_steps();
    if (s_notice == Notice::Steps) return;
    s_notice = want;
    {
        // Setup needs a phone camera: step 1 joins the hotspot (the password is in the QR, and a hold shows it for a
        // laptop), step 2 opens the setup page. One short line under the QR, as big as the title, and one that says
        // what the hold shows: a tap doesn't close this one.
        if (guest() && !settingslock::guest_wifi()) {  // the hotspot's password only after the settings PIN
            with_ui([&] { show_notice("No Wi-Fi", "Ask the puk's owner", "", ""); });
            apply_brightness();
            return;
        }
        const std::string ap = net::ap_ssid(), pw = net::ap_password();
        std::string body = "Scan 1 of 2: join the puk", reveal = ap + "\n" + (pw.empty() ? "No password" : pw);
        std::string hint = "Hold for the password";
        std::string qr = "WIFI:T:" + std::string(pw.empty() ? "nopass" : "WPA") + ";S:" + ap + ";P:" + pw + ";;";
        if (const std::string url = net::setup_url(); !url.empty()) {
            qr = url;
            body = "Scan to open setup";
            reveal = url;
            hint = "Hold for the address";
        } else if (net::ap_clients() > 0) {
            // A phone joined the hotspot. Phones don't reliably open the setup page by themselves,
            // so a second QR opens it in the browser.
            qr = "http://192.168.4.1/";
            body = "Now scan 2 of 2: set Wi-Fi";
            reveal = qr;
            hint = "Hold for the address";
        }
        with_ui([&] { show_notice("the puk setup", body, qr, reveal, false, hint); });
        apply_brightness();
    }
}

bool wake_screen(bool glance);
void on_busy_notice(bool on, const std::string& title, const std::string& body) {
    if (on) {
        s_notice = Notice::Busy;
        wake_screen();
        with_ui([&] { show_notice(title, body, "", "", true); });  // over the screen lock: it asks nothing
        apply_brightness();
    } else if (s_notice == Notice::Busy) {
        with_ui([] { hide_notice(); });
        s_notice = Notice::None;
        apply_brightness();
    }
}

// The levels every home screen shows (ui::set_levels). Wi-Fi: none in setup mode (the setup QR is up then);
// connecting until the first connection; lost once a connection dropped, or when nothing joined within 20 s of
// starting; joined, the signal in three levels (better than -67 dBm, down to -78, below), each change only past a
// 3 dB margin so a signal at a threshold doesn't flicker.
constexpr uint32_t WIFI_GIVE_UP_MS = 20000;
bool s_was_connected = false;

ui::Wifi wifi_level() {
    if (!ext::has_device_controls()) return ui::Wifi::None;
    const int ov = ext::wifi_signal_override();
    if (ov >= 0) {
        static const ui::Wifi map[] = {ui::Wifi::Lost, ui::Wifi::Weak,       ui::Wifi::Fair,
                                       ui::Wifi::Good, ui::Wifi::Connecting, ui::Wifi::None};
        return map[std::min(ov, 5)];
    }
    static int joined = 3;  // 1 weak, 2 fair, 3 good
    if (net::connected()) {
        s_was_connected = true;
        constexpr int FLOOR[] = {0, 0, -78, -67}, MARGIN = 3;  // FLOOR[n]: the level n starts above this
        const int r = net::rssi();
        if (r == 0) joined = 3;  // not read yet
        while (r && joined < 3 && r > FLOOR[joined + 1] + MARGIN) joined++;
        while (r && joined > 1 && r <= FLOOR[joined] - MARGIN) joined--;
        return joined == 3 ? ui::Wifi::Good : joined == 2 ? ui::Wifi::Fair : ui::Wifi::Weak;
    }
    if (net::setup_mode()) return ui::Wifi::None;
    return s_was_connected || now_ms() > WIFI_GIVE_UP_MS ? ui::Wifi::Lost : ui::Wifi::Connecting;
}

// The cable's moment (ui::charge, and its chime with the setting Sounds), while the puk is awake: with the screen
// off (asleep, standby) nothing, a dimmed one lit again for it; nothing in a conversation. Over a lock, the panels or
// the settings only the chime plays (ui::charge shows nothing there).
void cable_moment(ui::Charge c, audio::Earcon e, const char* what) {
    ESP_LOGI(TAG, "cable: %s", what);
    if (s_dim == 2 || s_dozing || s_standby || s_phase != Phase::Idle || botlink::call_open()) return;
    wake_screen();
    with_ui([c] { ui::charge(c); });
    sound(e);
}

// Every 200 ms: the cable going in (at once), coming out (once it has stayed out 0.7 s, so a wiggle, out and back
// in, is neither) and the battery full on it (the level at 100 with the charger stopped), never within 2 s of the
// cable going in, so plugged in full it is the lightning, then the battery full. Not what it was at boot.
// The charger starting again after FRESH_MS without charging is the cable going in too, even where the cable coming
// out went unseen (pulled while it charged, the voltage still high enough to pass for a full battery on the cable):
// on the cable with the charge done the battery is off the load, so nothing else brings it back down to recharge.
// The charger's status pin says the cable is in only while it charges (plugged in, even full, it charges a while
// first). Once it stops, the battery is full and the board runs from the cable alone, the battery off the load, so
// its voltage holds still (±2 mV on a puk, 2026-12-09): the cable coming out puts the load on it and it drops at once
// (15 to 25 mV, measured), though not below battery.cpp's FULL_HOLD_MV (4100) for a while, which board::on_cable
// waits for. So: the last 0.6 s of readings 12 mV under the highest of the 2.6 s before is the cable out. And when the
// charger stops, the voltage held at FULL_MV (4140) or more is it full, less the cable gone while it charged.
void check_cable() {
    static int was = -1;  // on the cable at the last look; -1: not looked yet
    static uint32_t out_at = 0, plug_at = 0, idle_since = 0;  // idle_since: not charging since then (0: charging)
    static bool full_seen = false;
    constexpr int WIN = 16, RECENT = 3, DROP_MV = 12, FULL_MV = 4140;
    constexpr uint32_t FULL_AFTER_PLUG_MS = 2000, FRESH_MS = 10000;
    static int win[WIN], wn = 0;   // readings since the charger stopped (on the cable): the last WIN of them
    static bool from_charge = false;  // and it had been charging
    const uint32_t now = now_ms();
    if (board::battery_percent() < 0) return;  // no battery to charge
    const bool chg = board::charging();
    if (was == 1 && chg && idle_since && now - idle_since >= FRESH_MS) {
        ESP_LOGI(TAG, "cable: charging again after %u s, so it went in again", (unsigned)((now - idle_since) / 1000));
        was = 0;
        out_at = 0;
    }
    if (chg) idle_since = 0;
    else if (!idle_since) idle_since = now ? now : 1;
    bool on;
    if (was < 0) {
        on = board::on_cable();
        wn = 0, from_charge = false;
    } else if (chg) {
        on = true;
        wn = 0, from_charge = true;
    } else if (!was) {
        on = false;
    } else {
        win[wn % WIN] = board::battery_mv_now();
        wn++;
        int recent = 0;
        for (int k = 1; k <= std::min(wn, RECENT); k++) recent += win[(wn - k) % WIN];
        recent /= std::min(wn, RECENT);
        if (wn < (from_charge ? RECENT : RECENT + 1)) {
            on = true;  // too soon to tell (the drop needs a reading before the recent ones)
        } else if (from_charge && wn == RECENT) {
            on = recent >= FULL_MV;  // the charger stopped: full, or the cable came out
        } else {
            int base = 0;
            for (int k = RECENT + 1; k <= std::min(wn, WIN); k++) base = std::max(base, win[(wn - k) % WIN]);
            on = recent >= base - DROP_MV;
        }
    }
    const bool full = on && !chg && board::battery_percent() >= 100;
    if (was < 0) {
        was = on;
        full_seen = full;
        return;
    }
    if (on && !was) {
        if (out_at) {
            out_at = 0;  // back in before it counted as out
        } else {
            plug_at = now ? now : 1;
            full_seen = false;
            cable_moment(ui::Charge::Plug, audio::Earcon::Plug, "in");
        }
    } else if (!on && was) {
        out_at = now ? now : 1;
    }
    if (out_at && !on && now - out_at >= 700) {
        out_at = 0;
        plug_at = 0;
        full_seen = false;
        cable_moment(ui::Charge::Unplug, audio::Earcon::Unplug, "out");
    }
    if (full && !full_seen && (!plug_at || now - plug_at >= FULL_AFTER_PLUG_MS)) {
        full_seen = true;
        cable_moment(ui::Charge::Full, audio::Earcon::Full, "the battery is full");
    }
    was = on;
}

void update_levels() {
    ui::Levels lv;
    lv.wifi = wifi_level();
    lv.battery = board::battery_percent();
    lv.charging = lv.battery >= 0 && board::charging();
    with_ui([&] { ui::set_levels(lv); });  // a no-op unless something changed
    if (update_quick()) update_settings_view();  // the network's name (the Wi-Fi page)
}

// ------------------------------------------------------------- handlers ---

// The end of a conversation the person opened (the app's tick, once it's idle again): how it went.
void convo_close() {
    if (!s_convo) return;
    s_convo = false;
    ext::on_conversation(s_convo_replied  ? ext::Conversation::Answered
                         : s_convo_failed ? ext::Conversation::Failed
                                          : ext::Conversation::Quiet);
}

void load_last_agent() {
    const std::string v = settings::value("last_agent");
    const size_t tab = v.find('\t');
    if (tab != std::string::npos && tab > 0 && tab + 1 < v.size()) {
        s_last_agent_prov = v.substr(0, tab);
        s_last_agent_bot = v.substr(tab + 1);
    }
}

void save_last_agent() {
    if (!have_bot()) return;
    const std::string prov = provider::active().id();
    if (prov == s_last_agent_prov && s_bot.remote_id == s_last_agent_bot) return;
    s_last_agent_prov = prov;
    s_last_agent_bot = s_bot.remote_id;
    settings::set_value("last_agent", prov + "\t" + s_bot.remote_id);
}

void convo_open() {
    convo_close();
    s_second_click_until = 0;
    save_last_agent();
    s_convo = true;
    s_convo_replied = s_convo_failed = false;
    ext::on_conversation(ext::Conversation::Started);
}

// Sleep only when nothing needs the puck: idle, no notice (or an idle setup QR with the screen off), on battery
// (on the cable—charging or full—the battery doesn't matter, and USB/mDNS stay up), no voice call, and the setup
// page not in use.
bool can_sleep() {
    if (!ext::has_sleep() || !ext::can_sleep()) return false;
    return s_phase == Phase::Idle && (s_notice == Notice::None || s_notice == Notice::Page) && !board::on_cable() &&
           !net::radio_kept_awake() && !s_call_open.load() && !audio::playing();
}

void doze_enter() {
    if (!ext::has_sleep() || s_dozing || now_ms() < s_doze_retry_at) return;
    if (!audio::pause()) {
        s_doze_retry_at = now_ms() + 10000;
        return;
    }
    board::boost_cpu(false);
    crash::set_dozing(true);
    net::set_dozing(true);
    board::doze(true, !s_standby);  // in standby the touch doesn't wake the processor at all
    s_dozing = true;
    ESP_LOGI(TAG, "light sleep: %s wakes it", s_standby ? "only BOOT" : "a tap or BOOT");
}

void doze_exit() {
    if (!s_dozing) return;
    board::doze(false);
    net::set_dozing(false);
    crash::set_dozing(false);
    s_dozing = false;
    ESP_LOGI(TAG, "awake from light sleep");
}

[[noreturn]] void deep_sleep() {
    ESP_LOGI(TAG, "deep sleep after %d min without a touch", settings::get().deep_sleep_min);
    botlink::hang_up();
    audio::pause();
    board::deep_sleep(!s_standby);  // from standby only BOOT starts it again
}

// The touch screen off (standby) or back on, for LVGL itself: no tap, swipe, hold or volume drag reaches the UI.
void set_standby(bool on) {
    if (on == s_standby) return;
    s_standby = on;
    with_ui([on] {
        for (lv_indev_t* i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
            if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) lv_indev_enable(i, !on);
    });
}

// ------------------------------------------------------------ screen lock ---

void go_idle();
void set_status(const std::string& s, uint32_t hide_after_ms);
bool wake_screen(bool glance);

bool lock_enabled() {
    return ext::has_device_controls() && screenlock::on();  // hosted in another app: that device's own lock
}

void lock_now(const char* why) {
    if (s_locked || !lock_enabled()) return;
    s_locked = true;
    ESP_LOGI(TAG, "screen locked (%s)", why);
    const uint32_t wait = screenlock::wait_ms();
    const bool owner_key = settingslock::on();  // both locks: the settings PIN unlocks both (doc/settings-lock.md)
    with_ui([wait, owner_key] { ui::show_lock(wait, "", screenlock::PIN_LEN, owner_key); });
}

// The screen has been off for the lock's "Lock after" (0: as soon as it went off).
void lock_if_due() {
    if (s_locked || !s_off_at || !lock_enabled()) return;
    if (now_ms() - s_off_at >= (uint32_t)screenlock::after_min() * 60000u) lock_now("the screen went off");
}

void unlock(const char* why) {
    if (!s_locked) return;
    s_locked = false;
    s_last_touch = now_ms();
    ESP_LOGI(TAG, "screen unlocked (%s)", why);
    with_ui([] {
        ui::hide_lock();
        ui::woke();  // a glance at the levels, as when the screen comes on
    });
}

// The keypad for a PIN set on the setup page: typed here, it turns the lock on.
void start_confirm() {
    if (s_confirming || s_locked) return;
    s_confirming = true;
    ESP_LOGI(TAG, "screen lock: the new PIN, to type on the puck");
    if (s_phase != Phase::Idle) {
        go_idle();
        audio::flush();
    }
    wake_screen();
    with_ui([] { ui::show_lock(0, "Type the new PIN\nBack/Sleep cancels"); });
}

void end_confirm(bool on) {
    if (!s_confirming) return;
    s_confirming = false;
    s_last_touch = now_ms();
    with_ui([] {
        ui::hide_lock();
        ui::woke();
    });
    set_status(on ? "Screen lock on" : "Screen lock not turned on", 3000);
}

// ---- the settings lock (doc/settings-lock.md) ----

void show_setup_page_qr();
bool update_quick();
void refresh_notice();

// The settings PIN typed: open as if unlocked until the screen dims (relock_owner).
void open_owner(const char* why) {
    s_owner_open = true;
    ESP_LOGI(TAG, "settings lock: open for the owner (%s)", why);
    update_quick();
    refresh_notice();  // the setup hotspot's QR, if it's up
}

void relock_owner(const char* why) {
    if (!s_owner_open) return;
    s_owner_open = false;
    s_wifi_only = false;
    ESP_LOGI(TAG, "settings lock: locked for guests again (%s)", why);
    with_ui([] {
        ui::close_settings();
        ui::hide_assistants();
    });
    update_quick();
    refresh_notice();
}

void open_sl_keypad(AfterPin then) {
    if (keypad_up()) return;
    s_sl_keypad = true;
    s_sl_then = then;
    ESP_LOGI(TAG, "settings lock: the keypad, for the settings PIN");
    const uint32_t wait = settingslock::wait_ms();
    with_ui([wait] { ui::show_lock(wait, "Settings PIN\nBack/Sleep cancels", settingslock::PIN_LEN); });
}

void close_sl_keypad() {
    if (!s_sl_keypad) return;
    s_sl_keypad = false;
    s_last_touch = now_ms();
    with_ui([] {
        ui::hide_lock();
        ui::woke();
    });
}

void answer_question(bool yes);

void after_owner_pin() {
    if (s_sl_then == AfterPin::Question) answer_question(true);
    else show_setup_page_qr();
}

// A question's answer (app::ask): it goes from the screen, and the extension hears of it.
void answer_question(bool yes) {
    if (!s_question) return;
    question_over(yes);  // first: putting its notice away below isn't a No
    if (s_notice != Notice::Question) return;
    with_ui([] { hide_notice(); });
    s_notice = Notice::None;
    apply_brightness();
    refresh_notice();
}

// No or Yes was tapped. A Yes that is the owner's alone, on a puck locked for guests: the settings PIN first, and the
// question waits under its keypad.
void on_answer(bool yes) {
    if (!s_question || keypad_up()) return;
    if (yes && s_question_owner && guest()) {
        s_question_until = now_ms() + 60000;
        open_sl_keypad(AfterPin::Question);
        return;
    }
    answer_question(yes);
}

// The keypad for a settings PIN set on the setup page: typed here, it turns the lock on.
void start_sl_confirm() {
    if (s_sl_confirming || keypad_up()) return;
    s_sl_confirming = true;
    ESP_LOGI(TAG, "settings lock: the new PIN, to type on the puck");
    if (s_phase != Phase::Idle) {
        go_idle();
        audio::flush();
    }
    wake_screen();
    with_ui([] { ui::show_lock(0, "Type the new settings PIN\nBack/Sleep cancels", settingslock::PIN_LEN); });
}

void end_sl_confirm(bool on) {
    if (!s_sl_confirming) return;
    s_sl_confirming = false;
    s_last_touch = now_ms();
    with_ui([] {
        ui::hide_lock();
        ui::woke();
        ui::close_settings();
        ui::hide_assistants();
    });
    if (on) {  // a volume over the top volume comes down to it
        Settings& st = settings::get();
        if (st.volume > settingslock::max_volume()) {
            st.volume = settingslock::max_volume();
            audio::set_volume(st.volume);
            settings::save();
        }
        s_owner_open = false;
    }
    update_quick();
    refresh_notice();
    set_status(on ? "Settings lock on" : "Settings lock not turned on", 3000);
}

void on_pin(const std::string& pin) {
    if (s_sl_confirming) {
        if (settingslock::confirm(pin) == settingslock::Check::Ok) end_sl_confirm(true);
        else with_ui([] { ui::lock_wrong(0); });  // not the PIN chosen on the page: not a wrong try, again
        return;
    }
    if (s_sl_keypad) {
        if (settingslock::check(pin) == settingslock::Check::Ok) {
            close_sl_keypad();
            open_owner("the settings PIN");
            after_owner_pin();
        } else {
            const uint32_t wait = settingslock::wait_ms();
            with_ui([wait] { ui::lock_wrong(wait); });
        }
        return;
    }
    // Both locks on: the screen lock's keypad takes the settings PIN too (its Owner key), which unlocks both.
    if (s_locked && settingslock::on() && pin.size() == (size_t)settingslock::PIN_LEN) {
        if (settingslock::check(pin) == settingslock::Check::Ok) {
            unlock("the settings PIN");
            open_owner("the settings PIN, at the screen lock");
        } else {
            const uint32_t wait = settingslock::wait_ms();
            with_ui([wait] { ui::lock_wrong(wait); });
        }
        return;
    }
    if (s_confirming) {
        if (screenlock::confirm(pin) == screenlock::Check::Ok) end_confirm(true);
        else with_ui([] { ui::lock_wrong(0); });  // not the PIN chosen on the page: not a wrong try, again
        return;
    }
    if (!s_locked) return;
    switch (screenlock::check(pin)) {
        case screenlock::Check::Ok: unlock("the PIN"); break;
        case screenlock::Check::Wrong:
        case screenlock::Check::Wait: {
            const uint32_t wait = screenlock::wait_ms();
            with_ui([wait] { ui::lock_wrong(wait); });
            break;
        }
    }
}

// Two minutes without a touch: the screen dims, and what was over the home screen goes.
void dim_screen() {
    s_second_click_until = 0;
    s_dim = 1;
    board::set_brightness(std::min(15, settings::get().brightness));
    with_ui([] { ui::dimmed(); });
    if (s_phase == Phase::Idle && !s_call_open.load() && !audio::playing()) audio::pause();
}

bool wake_screen(bool glance) {
    s_last_touch = now_ms();
    s_rest_dim = false;
    set_standby(false);
    s_standby_dark_at = 0;
    if (s_dim == 0) return false;
    lock_if_due();  // before the screen shows what's under the lock
    s_off_at = 0;
    if (ext::has_sleep()) doze_exit();
    s_dim = 0;
    board::set_brightness(screen_brightness());
    with_ui([glance] { ui::woke(glance); });  // a glance at the levels, unless an extension woke it (wake_quietly)
    return true;
}

// Top (BOOT) button, short press: standby. Screen off, the conversation stops and the voice call hangs up, so nothing
// listens. Only another press wakes it: touches are ignored until then (a pocket), and so is a bot speaking up.
void go_to_sleep();
void on_action(ui::Action a);

bool first_wifi_setup();
bool close_notice();

void call_shown();

// Start a call with the last agent used (if any, and still on the home carousel). True if it was found.
bool call_last_agent() {
    if (s_last_agent_bot.empty()) return false;
    int match = -1;
    for (int i = 0; i < (int)s_home.size(); i++) {
        if (s_home[i].prov && s_home[i].prov->id() == s_last_agent_prov &&
            s_home[i].bot.remote_id == s_last_agent_bot) {
            match = i;
            break;
        }
    }
    if (match < 0) return false;
    provider::Provider* to = s_home[match].prov;
    if (match != s_shown || s_bot.remote_id != s_last_agent_bot || (to && to != &provider::active())) {
        if (to && to != &provider::active()) {
            botlink::hang_up();
            Settings& st = settings::get();
            st.provider = to->id();
            settings::save();
            s_shown_provider = st.provider;
            s_shown_view = all_views_key();
            bots::use(to->roster_key());
            load_home_photos(match);
            if (s_synced_providers.find(to->id()) == s_synced_providers.end()) s_sync_started = false;
        }
        with_ui([&] { ui::go_to(match, false); });
        s_shown = match;
        select_bot(match);
        reset_view();
        update_quick();
        update_settings_view();
    }
    call_shown();
    return true;
}

// Start a call with the bot on the home screen, as the top button does.
void call_shown() {
    ESP_LOGI(TAG, "BOOT: call %s", s_bot.name.c_str());
    if (first_wifi_setup()) return;
    if (preflight()) {
        ring_connecting(true);  // at once, from the press: the call's dot runs until it can hear (tick)
        convo_open();
        start_listen(true);
    }
}

// After waking the screen, a second press calls the last agent.
void arm_second_click() {
    s_second_click_until = now_ms() + BOOT_DBLCLICK_MS;
    if (!s_second_click_until) s_second_click_until = 1;
}

void call_default_agent() {
    if (!call_last_agent() && s_shown >= 0 && s_shown < (int)s_home.size())
        call_shown();  // first use, before there is a last agent
}

void boot_press() {
    if (board::HAS_SCREEN) {
        const bool second = s_second_click_until != 0;
        s_second_click_until = 0;
        if (s_dim == 2 && !s_rest_dim) {
            wake_screen();
            arm_second_click();
        } else if (!second) {
            if (s_confirming) {
                screenlock::cancel_pending();
                end_confirm(false);
            } else if (s_sl_confirming) {
                settingslock::cancel_pending();
                end_sl_confirm(false);
            } else if (s_sl_keypad) close_sl_keypad();
            else if (s_question) answer_question(false);
            else if (!keypad_up() && ui::notice_visible()) close_notice();
            go_to_sleep();
        } else if (s_phase == Phase::Idle && !keypad_up() && !ui::notice_visible()) {
            call_last_agent();
        }
        return;
    }

    if (s_phase != Phase::Idle) on_action(ui::Action::HangUp);
    else if (s_notice == Notice::Page) close_notice();
    else if (!keypad_up()) call_default_agent();
}

void go_to_sleep() {
    s_second_click_until = 0;
    ESP_LOGI(TAG, "sleep (standby: only the top button wakes it)");
    if (s_phase != Phase::Idle) {
        go_idle();
        audio::flush();
    }
    reset_view();
    with_ui([] {
        ui::hide_assistants();
        ui::dimmed();
    });
    botlink::hang_up();
    s_dim = 2;
    s_off_at = now_ms();
    set_standby(true);
    lock_if_due();
    // Off from now on, touches already ignored; the screen goes dark once its card has said how to wake it (tick).
    with_ui([] { ui::show_standby(true); });
    s_standby_dark_at = now_ms() + STANDBY_CARD_MS;
}

// The standby card has been read: the screen dark, and the puk in light sleep when it may.
void standby_dark() {
    s_standby_dark_at = 0;
    with_ui([] { ui::show_standby(false); });
    board::set_brightness(0);
    if (ext::has_sleep() && settings::get().light_sleep_min > 0 && can_sleep()) doze_enter();
}

// ------------------------------------------------------------- the steps ---

// The steps' notice (Notice::Steps): what it shows, and what a tap put away (not again until the extension wants
// something else).
ui::Steps s_steps_shown, s_steps_put_away;

void hide_steps() {
    s_notice = Notice::None;
    with_ui([] { hide_notice(); });
    apply_brightness();
    refresh_notice();  // the setup hotspot's QR, if they stood in for it
}

// The extension's steps (ext::steps_wanted), each second. They come on an idle screen with nothing up but the setup
// QRs, which they take the place of, waking it if it dimmed meanwhile (whoever drives the setup from elsewhere doesn't
// touch the puk); then they follow what it wants, waking the screen when they change, until it wants none.
void update_steps() {
    ui::Steps want;
    const bool wanted = ext::has_device_controls() && !guest() && ext::steps_wanted(&want);
    if (!wanted || !(want == s_steps_put_away)) s_steps_put_away = {};
    if (s_notice == Notice::Steps) {
        if (!wanted) {
            hide_steps();
        } else if (!(want == s_steps_shown)) {
            s_steps_shown = want;
            if (!s_standby && !keypad_up()) wake_screen();
            with_ui([&] { ui::show_steps(want); });
        }
        return;
    }
    if (!wanted || want == s_steps_put_away) return;
    if (s_phase != Phase::Idle || s_standby || s_dozing || keypad_up()) return;
    bool room = s_notice == Notice::Page || s_notice == Notice::Setup;
    if (s_notice == Notice::None) with_ui([&] { room = ui::screen_free(); });
    if (!room) return;
    if (s_dim && (wake_screen(), keypad_up())) return;  // a screen lock came up first: they wait for the PIN
    s_notice = Notice::Steps;
    s_steps_shown = want;
    with_ui([&] {
        ext::setup_qr_hide();  // the setup page's QR, if it was up
        ui::show_steps(want);
    });
    apply_brightness();
}

bool first_wifi_setup();

// A tap on the notice showing, or the top button's short press: it goes, unless it must stay. True if it went.
bool close_notice() {
    if (s_notice == Notice::Setup && !net::connected()) return false;  // setup mode: its QR is the way on
    if (s_notice == Notice::Question) return false;  // only its buttons answer it
    if (s_notice == Notice::Steps) {  // put away until they change: the setup QR under them, if any, again
        s_steps_put_away = s_steps_shown;
        hide_steps();
        return true;
    }
    with_ui([] { hide_notice(); });
    if (s_notice == Notice::Setup) net::setup_done();  // on Wi-Fi: the hotspot closes too, once no phone is on it
    s_notice = Notice::None;
    apply_brightness();
    return true;
}

void on_tap() {
    if (s_standby) return;                      // a tap already on its way
    if (keypad_up()) return;                    // only the keypad (a scripted tap too)
    if (now_ms() < s_ignore_tap_until) return;  // the touch that woke it from light sleep
    if (wake_screen()) return;
    s_second_click_until = 0;
    if (first_wifi_setup()) return;
    if (ui::notice_visible()) {
        close_notice();
        return;
    }
    switch (s_phase) {
        case Phase::Idle:
            // Muted, the conversation starts all the same, with nothing going up: the call's Mute shows lit, a tap
            // on it to talk. Without the pill (call_buttons off), the badge does that.
            if (preflight()) {
                convo_open();
                start_listen(true);
            }
            break;
        // In a conversation a tap never ends it: a hand holding the puck touches the screen too easily. The call's
        // Hang up button does (on_action), or nobody talking for the listen window.
        case Phase::Listen:
            // Send what you said now. (Where the server hears when you've finished, open conversations, it's sent.)
            // Nothing to send: the face pulses, so the tap is seen to have been felt, and listening goes on.
            if (!open_convo() && s_heard && s_turn) {
                botlink::commit();
                to_think();
            } else {
                with_ui([] { ui::pulse(); });
            }
            break;
        case Phase::Think:
        case Phase::Speak:
            // Stop the bot and listen (chime): say the next thing. (With talk-over, talking over it does the same.)
            ESP_LOGI(TAG, "tap: stopping the bot, listening");
            interrupt();
            break;
    }
}

void open_settings();

// Press and hold: the settings. Not during a conversation, where a hand resting on the screen opened them over it;
// nor for a guest, whose hold used to bring up the owner's keypad (the owner's way in is the top button held 5 s:
// doc/settings-lock.md).
void on_long_press() {
    if (keypad_up()) return;
    if (wake_screen()) return;
    s_second_click_until = 0;
    if (s_phase != Phase::Idle || guest()) return;
    if (ext::on_long_press()) return;
    open_settings();  // as the quick panel's Settings
}

// The settings' pages (the quick panel's Settings, press and hold). The first time ever, a ghost finger shows their
// two swipes.
void open_settings() {
    if (guest()) return;  // the settings PIN first (the top button held 5 s opens its keypad)
    s_wifi_only = false;
    Settings& st = settings::get();
    const bool first = !(st.seen & settings::SEEN_SETTINGS_HINT);
    if (first) {
        st.seen |= settings::SEEN_SETTINGS_HINT;
        settings::save();
    }
    update_settings_view();
    net::look_for_networks();  // the Wi-Fi page's list, as it is now (it tells when it knows: Ev::NetState)
    with_ui([first] { ui::show_settings(first); });
}

// What the setup page's QR on the screen was asked for (Notice::Page). The page is told in GET /api/state, never in
// the QR's link, and opens there.
app::SetupFor s_setup_for = app::SetupFor::Page;
std::string s_setup_provider;  // Configure, Buy: the assistant's id

// The setup page's QR, full screen: over the hotspot's notice too, once the puck has joined. False: the puck isn't on
// Wi-Fi, it is busy with an update, or a guest would get the owner's part of the setup page (doc/settings-lock.md).
bool open_setup_qr(app::SetupFor what, const std::string& provider_id, const std::string& title, const std::string& body) {
    const std::string ip = net::ip();
    if (ip.empty() || s_notice == Notice::Busy || (guest() && what != app::SetupFor::Page)) return false;
    if (s_notice == Notice::Setup) net::setup_done();  // in place of the hotspot's QR: the hotspot closes too
    s_notice = Notice::Page;
    s_setup_for = what;
    s_setup_provider = provider_id;
    with_ui([] { ui::close_panel(); });
    show_page_qr(title, body, "http://" + ip + "/", "");
    apply_brightness();
    return true;
}

// The way to the setup page (the quick panel's Setup, the settings' Setup page, BOOT held 5 s). On Wi-Fi, its QR;
// offline, setup mode, with the hotspot's QR.
void show_setup_page_qr() {
    if (guest() && !settingslock::guest_wifi()) return;  // the setup page is the owner's (doc/settings-lock.md)
    if (net::ip().empty()) {
        ESP_LOGI(TAG, "setup page asked for, not on Wi-Fi: setup mode");
        with_ui([] { ui::close_panel(); });
        net::enter_setup();  // refresh_notice shows the hotspot's QR
        return;
    }
    open_setup_qr(app::SetupFor::Page, "", "Setup page", "Scan to open setup");
}

// Assistant p isn't set up: the setup page's QR, and the page opens at p. Signing in and keys are the page's, never a
// QR of the assistant's own on the puck.
void set_up(provider::Provider& p) {
    app::show_setup_qr(app::SetupFor::Configure, p.id(), std::string("Set up ") + p.name(), "Scan to open setup");
}

// The setup page's QR was asked for an assistant, and that assistant is ready (allowed and set up): the puck uses it,
// and the QR goes. For the gate's sign-in, once its claims are valid. The page stays open on the phone.
void settle_setup_qr() {
    if (s_notice != Notice::Page || s_setup_for == app::SetupFor::Page) return;
    if (s_setup_for == app::SetupFor::SignIn) {
        if (!ext::gate_claims_valid()) return;
    } else {
        provider::Provider* p = provider::find(s_setup_provider);
        if (!p || !allowed(*p) || !p->linked()) return;
        use_assistant(*p);
    }
    s_notice = Notice::None;
    with_ui([] { hide_notice(); });
    apply_brightness();
}

// An assistant was set up or given up: when the one in use can't call and another one can, the puck uses that one
// (in_place_of). The puck's default, or one signed out of, doesn't stay in use with no key while another has one.
void settle_in_use() {
    if (provider::Provider* to = in_place_of(provider::active())) use_assistant(*to);
}

// The first join ever, on a puck without an access gate (with one, its sign-in's QR: ext::gate_on_net_connected).
bool first_wifi_setup() {
    if (!ext::has_device_controls() || guest() || ext::gate_enabled()) return false;
    Settings& st = settings::get();
    if ((st.seen & settings::SEEN_FIRST_WIFI) || st.wifis.empty() || !net::connected() ||
        s_phase != Phase::Idle || (s_notice != Notice::None && s_notice != Notice::Setup)) return false;
    wake_screen();
    if (!open_setup_qr(app::SetupFor::Page, "", "Setup page", "Scan to open setup")) return false;
    st.seen |= settings::SEEN_FIRST_WIFI;
    settings::save();
    return true;
}

void pick_assistant(int index);

// Who says hello in the tutorial: the bot on the first page, or the assistant behind the HUD or custom scene.
std::string tutorial_hello() {
    return jarvis() ? std::string("Jarvis") : open_convo() ? provider::active().name() : s_bot.name;
}

// A control of the quick panel.
void on_action(ui::Action a) {
    s_last_touch = now_ms();
    s_second_click_until = 0;
    switch (a) {
        case ui::Action::Mute:
            s_muted = !s_muted;
            ESP_LOGI(TAG, "microphone %s", s_muted ? "off" : "on");
            if (!s_muted) sound(audio::Earcon::Tick);  // before the mic opens again (below)
            if (s_muted && s_phase == Phase::Listen && !open_convo() && s_heard && s_turn) {  // what you said goes
                botlink::commit();
                to_think();
            } else if (s_muted && s_phase != Phase::Idle) {  // the call goes on, the bot too; nothing goes up
                audio::set_capture(false);
                s_mic_open = false;
                if (s_phase == Phase::Listen) {
                    s_listen_window = CONVO_QUIET_MS;
                    s_listen_deadline = now_ms() + s_listen_window;
                }
            } else if (!s_muted && s_phase == Phase::Listen) {  // listening again, for a new window
                s_mic_open = true;
                audio::set_capture(true);
                s_listen_window = open_convo() ? CONVO_QUIET_MS : LISTEN_FOLLOWUP_MS;
                s_listen_deadline = now_ms() + s_listen_window;
            }
            // (Back on while the bot thinks or speaks: the mic opens when it listens next.)
            if (s_muted) sound(audio::Earcon::Tick);  // once the mic is closed
            update_quick();
            break;
        case ui::Action::HangUp:
            ESP_LOGI(TAG, "hang up");
            if (s_phase != Phase::Idle) {
                go_idle();
                audio::flush();
                sound(audio::Earcon::End);
            }
            botlink::hang_up();
            reset_view();
            break;
        case ui::Action::Sleep:
            go_to_sleep();
            break;
        case ui::Action::Assistant:
            if (!ext::gate_claims_valid()) {
                with_ui([] { ui::close_panel(); });
                show_locked(provider::active());
            } else if (choosable().size() >= 2) {
                with_ui([] { ui::close_panel(); });
                choose_assistant("Assistant");
            }
            break;
        case ui::Action::Setup:
            show_setup_page_qr();
            break;
        case ui::Action::Extra:
            with_ui([] { ui::close_settings(); });
            ext::gate_on_action();
            break;
        case ui::Action::Settings:
            open_settings();
            break;
        case ui::Action::Tutorial: {  // the settings' Tutorial page: the lessons again, out of a conversation
            const bool can = s_phase == Phase::Idle && have_bot() && linked(provider::active());
            const std::string name = can ? tutorial_hello() : std::string();
            with_ui([name] { ui::replay_tutorial(name); });
            break;
        }
        case ui::Action::Wifi:  // the Wi-Fi page alone (panel's network line, or a guest's Wi-Fi button)
            if (!ext::has_device_controls() || (guest() && !settingslock::guest_wifi())) break;
            with_ui([] { ui::close_panel(); });
            s_wifi_only = true;
            update_settings_view();
            net::look_for_networks();
            with_ui([] { ui::show_settings(false); });
            break;
        case ui::Action::Restart:
            ESP_LOGI(TAG, "restart (the settings' Restart page)");
            net::reboot_soon();  // as the setup page's Restart
            break;
    }
}

void on_settings_changed(bool wifi, bool key);

// A value changed on the settings' pages: through the setup page's own path (settings::apply_json, then
// on_settings_changed), as if the page had sent it.
void on_setting(ui::Setting which, int v) {
    s_last_touch = now_ms();
    cJSON* o = cJSON_CreateObject();
    switch (which) {
        case ui::Setting::Volume: cJSON_AddNumberToObject(o, "volume", v); break;
        case ui::Setting::Brightness: cJSON_AddNumberToObject(o, "brightness", v); break;
        case ui::Setting::TextSize: {
            static const char* const NAMES[3] = {"smaller", "normal", "larger"};
            cJSON_AddStringToObject(o, "text_size", NAMES[std::clamp(v, 0, 2)]);
            break;
        }
        case ui::Setting::Speed: cJSON_AddNumberToObject(o, "speed", v / 100.0); break;
        case ui::Setting::Words: cJSON_AddBoolToObject(o, "show_words", v != 0); break;
        case ui::Setting::Interrupt: cJSON_AddBoolToObject(o, "talk_over", v != 0); break;
        case ui::Setting::Sounds: cJSON_AddBoolToObject(o, "sounds", v != 0); break;
        case ui::Setting::Toggle1:
        case ui::Setting::Toggle2:
        case ui::Setting::Toggle3:  // an extension's own: it keeps it
            cJSON_Delete(o);
            ext::set_toggle((int)which - (int)ui::Setting::Toggle1, v != 0);
            update_settings_view();
            return;
        case ui::Setting::Sleep:
            if (v >= 0 && v < (int)s_sleep_mins.size()) cJSON_AddNumberToObject(o, "light_sleep_min", s_sleep_mins[v]);
            break;
        case ui::Setting::Assistant:  // asked first on its page; switched as the chooser does
            cJSON_Delete(o);
            pick_assistant(v);
            return;
        case ui::Setting::Wifi:  // asked first on its page; the conversation ends, as its link is about to drop
            cJSON_Delete(o);
            if (v < 0 || v >= (int)s_wifi_names.size()) return;
            ESP_LOGI(TAG, "Wi-Fi: joining %s (picked in the settings)", s_wifi_names[v].c_str());
            if (s_phase != Phase::Idle) go_idle();
            net::join_network(s_wifi_names[v]);
            return;
        case ui::Setting::Voice:
            if (v >= 0 && v < (int)s_voice_ids.size() && !s_voice_key.empty())
                cJSON_AddStringToObject(o, s_voice_key.c_str(), s_voice_ids[v].c_str());
            break;
        default: break;
    }
    char* json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    bool added = false, wifi = false, key = false;
    if (json && settings::apply_json(json, &added, &wifi, &key)) on_settings_changed(wifi, key);
    cJSON_free(json);
}

void on_page(int idx) {
    // A swipe's pages can come to rest after the top button's press: the page is taken, but standby stays (only the
    // button wakes it).
    if (!s_standby) {
        wake_screen();
        s_second_click_until = 0;
    }
    s_shown = idx;
    if (idx < 0 || idx >= (int)s_home.size()) return;
    stop_turn();
    s_phase = Phase::Idle;
    audio::set_capture(false);
    audio::flush();
    provider::Provider* to = s_home[idx].prov;
    if (to && to != &provider::active()) {
        ESP_LOGI(TAG, "assistant: %s", to->name());
        botlink::hang_up();
        Settings& st = settings::get();
        st.provider = to->id();
        settings::save();
        s_shown_provider = st.provider;
        s_shown_view = all_views_key();
        bots::use(to->roster_key());
        load_home_photos(idx);
        if (s_synced_providers.find(to->id()) == s_synced_providers.end()) s_sync_started = false;
        select_bot(idx);
        reset_view();
        update_quick();
        update_settings_view();
        return;
    }
    select_bot(idx);
    reset_view();
}

void rebuild_home(bool jump_to_active = false);
void on_bots_changed();
void start_sync(provider::Provider* p = nullptr);

// Each provider's sign-in and bot sync, shown in the setup portal (written by the login/roster tasks and the app
// task; s_links_mu).
struct LinkState {
    std::string login = "idle";  // idle | waiting | denied | failed
    std::string url, code;
    std::string prompt;          // Link::prompt: what the setup page says instead of its own sentence
    std::string sync = "idle";   // idle | syncing | ok | error
    std::string sync_msg;
    int synced = 0;
};
std::mutex s_links_mu;
std::map<std::string, LinkState> s_links;  // by provider id (and optional external sign-in flows)
std::atomic<uint32_t> s_login_gen{0};
std::atomic<bool> s_syncing{false};

void set_login(const std::string& id, const char* state, const std::string& url = "", const std::string& code = "") {
    std::lock_guard<std::mutex> l(s_links_mu);
    LinkState& s = s_links[id];
    s.login = state;
    s.url = url;
    s.code = code;
    s.prompt.clear();
}
void set_login(provider::Provider& p, const char* state, const std::string& url = "", const std::string& code = "") {
    set_login(std::string(p.id()), state, url, code);
}

void set_sync(const std::string& id, const char* state, const std::string& msg = "") {
    std::lock_guard<std::mutex> l(s_links_mu);
    LinkState& s = s_links[id];
    s.sync = state;
    s.sync_msg = msg;
}
void set_sync(provider::Provider& p, const char* state, const std::string& msg = "") { set_sync(std::string(p.id()), state, msg); }

void on_link(botlink::Event* ev) {
    if (ev->type == botlink::Event::Incoming) {
        // The bot speaks up on its own (a task it was given on the call finished): play it while idle on that bot's
        // page. What the person had open over it (settings, quick panel, assistant chooser, or tutorial) stays open,
        // with a "Tap to stop" pill over it. Under a notice (setup, a sign-in, an update) or the lock, drop it so
        // the reply stays in its chat.
        bool room = false, bg = false;
        if (!s_standby && !keypad_up() && s_phase == Phase::Idle && have_bot() && !s_turn && ev->text == s_bot.remote_id)
            with_ui([&] {
                room = !ui::notice_visible() && !ui::lock_shown();
                bg = room && ui::overlay_shown();
            });
        if (!room) {
            ESP_LOGI(TAG, "the bot spoke up while %s: left in its chat",
                     s_standby ? "in standby" : keypad_up() ? "locked" : s_phase == Phase::Idle && !s_turn ? "elsewhere" : "busy");
            if (botlink::current() == ev->turn) {
                botlink::cancel();
                audio::flush();  // the first words may already be queued
            }
            return;
        }
        ESP_LOGI(TAG, "the bot speaks up on its own%s", bg ? " (keeping overlay)" : "");
        wake_screen();
        s_turn = ev->turn;
        s_turn_done = s_spoke = false;
        s_bg_reply = bg;
        s_segs.clear();
        s_seg_word = 0;
        s_phase = Phase::Think;
        s_think_at = now_ms();
        s_layout_reset_at = 0;
        if (!bg && talk_over()) {  // the mic opens too: the person can cut in
            s_mic_open = true;
            audio::set_capture(true);
        }
        with_ui([bg] {
            if (!bg) ui::set_layout(ui::Layout::Convo);
            ui::set_face(ui::Face::Think);
            ui::set_reply_stop(bg);
            if (!bg) {
                ui::set_status("");
                ui::set_user_text("", false);
            }
        });
        return;
    }
    if (!s_turn || ev->turn != s_turn) return;  // from an abandoned turn
    s_think_at = now_ms();
    switch (ev->type) {
        case botlink::Event::Heard:
            if (s_phase == Phase::Listen) {
                s_heard = true;
                s_last_touch = now_ms();
            }
            break;
        case botlink::Event::SpeechEnd:
            if (s_phase == Phase::Listen) to_think();
            break;
        case botlink::Event::SpeechDiscarded:
            // The local detector may already have ended speech and closed capture.
            if (s_phase == Phase::Listen || s_phase == Phase::Think) {
                show_listening(false);
                s_mic_open = !s_muted;
                audio::set_capture(!s_muted);
            }
            break;
        case botlink::Event::UserText:
            s_user_text = ev->text;  // kept for the turn, never shown: the screen is the bot's
            break;
        case botlink::Event::Activity:
            if (s_phase == Phase::Think && !jarvis()) set_status(ev->text);
            break;
        case botlink::Event::SayStart: {
            Seg seg{ev->start};
            build_words(ev->text, &seg.words, &seg.units);
            s_segs.push_back(std::move(seg));
            if (!s_spoke) ext::on_reply();
            s_spoke = true;
            if (s_convo) s_convo_replied = true;
            if (s_phase == Phase::Think || s_phase == Phase::Listen) {
                if (!talk_over()) {
                    audio::set_capture(false);
                    s_mic_open = false;
                }
                s_phase = Phase::Speak;
                s_status_hide_at = s_error_at = 0;
                s_send_shown = -1;
                const bool words = settings::get().show_words && provider::active().caps().word_pill;
                with_ui([&] {
                    ui::set_sending(-1);
                    ui::set_face(ui::Face::Speak);
                    ui::set_status("");
                    ui::pill_show(words);
                });
            }
            break;
        }
        case botlink::Event::SayDone:
            for (auto& s : s_segs)
                if (s.start == ev->start) s.samples = std::max<uint32_t>(ev->samples, 1);
            break;
        case botlink::Event::Done:
            s_turn_done = true;
            break;
        case botlink::Event::Bye:
            s_bye = true;
            break;
        case botlink::Event::Error:
            if (ev->auth) {
                provider::Provider& p = provider::active();
                set_sync(p, "error", std::string(p.name()) + " sign-in expired");
            }
            if (s_phase == Phase::Idle) break;
            audio::flush();
            fail(ev->text.c_str(), !ev->auth);
            break;
        case botlink::Event::Incoming:
            break;  // handled above
        case botlink::Event::Interrupted: {
            // The person talked over the bot (talk-over). Stop it and listen on: no chime, the mic never closed and
            // what they are saying is already going up.
            if (s_phase != Phase::Think && s_phase != Phase::Speak) break;
            ESP_LOGI(TAG, "interrupted by voice");
            ext::on_interrupted();
            audio::flush();
            s_segs.clear();
            s_seg_word = 0;
            s_turn_done = s_spoke = false;
            s_bye = false;
            s_phase = Phase::Listen;
            s_heard = true;
            s_last_touch = now_ms();
            s_listen_window = open_convo() ? CONVO_QUIET_MS : LISTEN_FOLLOWUP_MS;
            s_listen_deadline = now_ms() + s_listen_window;
            s_layout_reset_at = 0;
            s_user_text.clear();
            s_mic_open = true;
            audio::set_capture(true);
            s_send_shown = -1;
            with_ui([&] {
                ui::set_sending(-1);
                ui::set_layout(ui::Layout::Convo);
                ui::set_face(ui::Face::Listen);
                ui::set_status("");
                ui::pill_show(false);
            });
            break;
        }
    }
}

// A fresh roster from provider p (app task). One that isn't in use (synced from its page in the setup portal, or
// switched away from during the sync) goes to its own saved roster, for when it's in use again.
// Settings-locked (doc/settings-lock.md): an agent new to the roster (one the owner just made on the service, say)
// arrives hidden, so guests only see what the owner chose to show.
void hide_new(const std::vector<Bot>& before, std::vector<Bot>& merged) {
    if (!settingslock::on()) return;
    for (Bot& b : merged) {
        const bool known = std::any_of(before.begin(), before.end(), [&](const Bot& o) { return o.id == b.id; });
        if (!known && !b.hidden) {
            b.hidden = true;
            ESP_LOGI(TAG, "settings lock: %s is new, hidden until the owner shows it", b.name.c_str());
        }
    }
}

void apply_roster(provider::Provider* p, std::vector<Bot>* remote_bots) {
    s_synced_providers.insert(p->id());
    if (p != &provider::active()) {
        bool custom = false;
        const std::vector<Bot> before = bots::load_for(p->roster_key(), &custom);
        std::vector<Bot> merged = p->merge_roster(before, *remote_bots);
        hide_new(before, merged);
        delete remote_bots;
        if (!custom) bots::sort_by_name(merged);
        if (bots::to_json(merged) == bots::to_json(before)) return;
        ESP_LOGI(TAG, "roster synced from %s: %u bots", p->name(), (unsigned)merged.size());
        bots::replace_for(p->roster_key(), std::move(merged));
        rebuild_home(false);
        return;
    }
    std::vector<Bot> merged = p->merge_roster(bots::all(), *remote_bots);
    hide_new(bots::all(), merged);
    delete remote_bots;
    if (!bots::custom_order()) bots::sort_by_name(merged);
    if (bots::to_json(merged) == bots::to_json()) return;
    ESP_LOGI(TAG, "roster synced from %s: %u bots", p->name(), (unsigned)merged.size());
    bots::replace(std::move(merged));
    on_bots_changed();
}

void roster_task(void* arg) {
    auto* p = static_cast<provider::Provider*>(arg);
    auto* list = new std::vector<Bot>;
    std::string err;
    if (p->fetch_roster(list, &err)) {
        const int synced = (int)list->size();
        std::vector<photos::Want> pics;
        for (const auto& b : *list) pics.push_back({b.remote_id, b.avatar_url, b.avatar_version});
        Ev* e = new Ev{Ev::Roster};
        e->roster = list;
        e->prov = p;
        post(e);
        // Then the bots' custom pictures (new or changed ones only): the bots show their shapes until they're in.
        // Still under s_syncing, so two syncs never download at once. Another assistant's bots (not in use): their
        // pictures are only saved, for when it is, and the setup page.
        photos::sync(p->id(), pics, p == &provider::active());
        // Done only now: the setup page reloads the bots and their pictures when the sync is no longer "syncing".
        std::lock_guard<std::mutex> l(s_links_mu);
        LinkState& s = s_links[p->id()];
        s.sync = "ok";
        s.sync_msg.clear();
        s.synced = synced;
    } else {
        ESP_LOGW(TAG, "roster sync failed: %s", err.c_str());
        set_sync(*p, "error", err);
        delete list;
    }
    s_syncing = false;
    vTaskDeleteWithCaps(nullptr);  // its stack is in PSRAM
}

// Syncs a provider's bots (the active one's by default).
void start_sync(provider::Provider* which) {
    if (crash::safe_mode()) return;  // no assistant, so nothing of its to fetch
    if (s_syncing.exchange(true)) return;
    provider::Provider& p = which ? *which : provider::active();
    set_sync(p, "syncing");
    if (xTaskCreatePinnedToCoreWithCaps(roster_task, "roster", 10 * 1024, &p, 3, nullptr, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_syncing = false;
        set_sync(p, "error", "out of memory");
    }
}

void pick_assistant(int index);
bool s_net_was = false;  // on Wi-Fi, as the last Ev::NetState found it

void handle(Ev* e) {
    if (e == &s_wake_ev) return;  // static wake sentinel posted from ISR; tick() inspects wake sources
    // Locked: what the screen's gestures and controls ask for waits for nobody (only the keypad shows; scripted taps
    // and actions land here too).
    static const Ev::Kind GESTURES[] = {Ev::Tap, Ev::LongPress, Ev::Page, Ev::Volume, Ev::Brightness,
                                        Ev::Action, Ev::Setting, Ev::Assistant};
    if (keypad_up() && std::find(std::begin(GESTURES), std::end(GESTURES), e->kind) != std::end(GESTURES)) {
        ESP_LOGI(TAG, "locked: a gesture or control ignored");
        delete e;
        return;
    }
    // Settings-locked for guests (doc/settings-lock.md): talking, mute, the levels and swiping stay; the rest is the
    // owner's. The guests' Wi-Fi page and its "Add with phone", when guests can change the Wi-Fi.
    if (guest()) {
        bool drop = false;
        const bool gw = settingslock::guest_wifi();
        if (e->kind == Ev::Assistant) drop = true;
        else if (e->kind == Ev::Setting) drop = !(gw && s_wifi_only && e->setting == ui::Setting::Wifi);
        else if (e->kind == Ev::Action) {
            const ui::Action a = (ui::Action)e->i;
            drop = !(a == ui::Action::Mute || a == ui::Action::HangUp ||
                     (gw && (a == ui::Action::Wifi || (a == ui::Action::Setup && s_wifi_only))));
        } else if (e->kind == Ev::Volume) e->i = std::min(e->i, settingslock::max_volume());
        if (drop) {
            ESP_LOGI(TAG, "settings lock: a control ignored");
            delete e;
            return;
        }
    }
    switch (e->kind) {
        case Ev::Link:
            on_link(e->bl);
            delete e->bl;
            break;
        case Ev::Assistant:
            pick_assistant(e->i);
            break;
        case Ev::Roster:
            if (s_phase == Phase::Idle) {
                apply_roster(e->prov, e->roster);
            } else {
                delete s_pending_roster;
                s_pending_roster = e->roster;
                s_pending_prov = e->prov;
            }
            break;
        case Ev::Tap:
            on_tap();
            break;
        case Ev::LongPress:
            on_long_press();
            break;
        case Ev::Page:
            on_page(e->i);
            break;
        case Ev::Volume:
            settings::get().volume = e->i;
            audio::set_volume(e->i);
            break;
        case Ev::Brightness:
            settings::get().brightness = e->i;
            apply_brightness();
            break;
        case Ev::Save:
            settings::save();
            update_quick();
            break;
        case Ev::Action:
            on_action((ui::Action)e->i);
            break;
        case Ev::Setting:
            on_setting(e->setting, e->i);
            break;
        case Ev::Call:
            (*e->fn)();
            xSemaphoreGive(e->done);
            break;
        case Ev::NetState:
            update_levels();
            update_settings_view();  // the networks in range (the Wi-Fi page), after a scan
            refresh_notice();
            if (const bool on = net::connected(); on != s_net_was) {
                s_net_was = on;
                if (on) {
                    ext::gate_on_net_connected();
                    ready_notes();
                }
            }
            first_wifi_setup();
            break;
        case Ev::Ext:
            ext::on_app_event(e->i);
            break;
        case Ev::Tutorial:
            settings::get().seen |= settings::SEEN_TUTORIAL;
            settings::save();
            break;
        case Ev::PanelLabels:
            settings::get().seen |= settings::SEEN_PANEL_LABELS;
            settings::save();
            update_quick();
            break;
        case Ev::LockTouch:
            s_last_touch = now_ms();
            if (s_dim) wake_screen();  // a finger on the keypad of a dim screen: it only wakes it (ui/lockscreen.cpp)
            break;
        case Ev::PinKey:
            sound(audio::Earcon::Tick);
            break;
        case Ev::Pin:
            on_pin(e->text);
            break;
        case Ev::Answer:
            on_answer(e->i != 0);
            break;
        case Ev::Answered:
            ext::on_answer(e->i, !e->text.empty());
            break;
        case Ev::Wake:
            break;
    }
    delete e;
}

// Retry the first setup QR if another notice was in the way. Start the first bot's tutorial on a free screen.
void first_minutes() {
    if (!ext::has_device_controls()) return;
    Settings& st = settings::get();
    if (first_wifi_setup()) return;
    if (s_phase != Phase::Idle || s_notice != Notice::None || s_standby || s_dim || guest()) return;
    if (!(st.seen & settings::SEEN_TUTORIAL) && !board::HAS_SCREEN) {  // its lessons are the screen's gestures
        st.seen |= settings::SEEN_TUTORIAL;
        settings::save();
        return;
    }
    if (!(st.seen & settings::SEEN_TUTORIAL) && have_bot() && linked(provider::active()) && !ext::hold_tutorial()) {
        const std::string name = tutorial_hello();
        with_ui([&] { ui::start_tutorial(name); });  // seen when it ends (Ev::Tutorial)
    }
}

void tick() {
    const uint32_t now = now_ms();
    update_rsvp();
    ext::setup_qr_tick(now);
    ext::on_tick(now);
    // A question nobody answers is a No; while its Yes waits for the settings PIN, the keypad's own time counts.
    if (s_question && !s_sl_keypad && (int32_t)(now - s_question_until) >= 0) answer_question(false);

    // Answers that landed for a bot while no call with it was up: a dot on its page, a hint when idle on it.
    static uint32_t news_checked = 0;
    if (!s_dozing && now - news_checked >= 1000) {
        news_checked = now;
        std::vector<std::string> n = jarvis() ? std::vector<std::string>() : botlink::news();
        if (n != s_news) {
            s_news = std::move(n);
            const bool idle = s_phase == Phase::Idle && !s_status_hide_at;
            const std::string hint = idle_hint();
            with_ui([&] {
                ui::set_news(s_news);
                if (idle) ui::set_status(hint);
            });
        }
    }

    // The levels on screen: the battery, the cable, the signal, and connecting turning into lost after
    // WIFI_GIVE_UP_MS without any network event.
    static uint32_t levels_checked = 0, cable_checked = 0;
    if (!s_dozing && now - cable_checked >= 200) {
        cable_checked = now;
        check_cable();
    }
    if (!s_dozing && now - levels_checked >= 1000) {
        levels_checked = now;
        update_levels();
        // A finger the app isn't told of (on the quick panel, paging through the settings) keeps the screen on too.
        uint32_t idle = 0;
        with_ui([&] { idle = lv_display_get_inactive_time(nullptr); });
        if (s_dim == 0 && idle < now - s_last_touch) s_last_touch = now - idle;
        update_steps();
        first_minutes();
        update_ring_dot();
    }

    // Jarvis HUD: ONLINE while the voice call is open, READY once it has hung up (told to the UI on change only).
    static bool call_shown = false;
    static Phase last_phase = Phase::Idle;
    static bool last_call_open = false;
    const bool call = botlink::call_open();
    s_call_open = call;
    if (!s_dozing || call != last_call_open) crash::note(provider::active().id(), call);
    if (s_phase != last_phase || call != last_call_open) {
        last_phase = s_phase;
        last_call_open = call;
        net::update_radio_ps();
        board::boost_cpu(s_phase != Phase::Idle);
    }
    bool run_idle_tick = s_phase == Phase::Idle && !call && !s_dozing;
#ifdef THEPUK_LOCAL_CONTROL
    auto allowed = ext::VoiceAction::None;
    if (!board::HAS_SCREEN && !s_standby && !s_muted && !s_boot_down_at && !board::boot_button_down() &&
        s_notice == Notice::None && !keypad_up()) {
        if (run_idle_tick && !audio::playing() && !audio::capturing() && net::connected() && !s_home.empty())
            allowed = ext::VoiceAction::Call;
        else if (s_convo && s_phase != Phase::Idle && audio::capturing() && (!audio::playing() || audio::duplex()))
            allowed = ext::VoiceAction::HangUp;
    }
    const auto voice = ext::voice_control(allowed);
    if (voice == ext::VoiceState::Matched) {
        if (allowed == ext::VoiceAction::Call) call_default_agent();
        if (allowed == ext::VoiceAction::HangUp) on_action(ui::Action::HangUp);
        run_idle_tick = false;
    } else if (run_idle_tick && voice == ext::VoiceState::Listening) {
        audio::resume();
        run_idle_tick = false;
    }
#endif
    if (run_idle_tick) audio::idle_tick();
    if (call != call_shown) {
        call_shown = call;
        with_ui([call] { ui::set_call_open(call); });
    }

    // The call's buttons while a conversation is on (told to the UI on change only).
    // Without the pill (the setting call_buttons off: only the top button), a small mic-off badge while muted.
    static bool buttons_shown = false, muted_shown = false, pill_shown = true;
    const bool pill = settings::get().call_buttons;
    if ((s_phase != Phase::Idle) != buttons_shown || s_muted != muted_shown || pill != pill_shown) {
        buttons_shown = s_phase != Phase::Idle;
        muted_shown = s_muted;
        pill_shown = pill;
        with_ui([] { ui::set_call_buttons(buttons_shown, muted_shown, pill_shown); });
    }
    // The board's own mute, where it has one (off in the chip, and its LED): it follows the app's, whatever set it,
    // between conversations too.
    board::set_mic_mute(s_muted);

#if defined(CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800) && defined(THEPUK_TEST_CONSOLE)
    // XL bench: only counters and levels over USB, no samples.
    static uint32_t last_meter = 0;
    static float mic_max = 0, spk_max = 0;
    if (s_phase != Phase::Idle) {
        mic_max = std::max(mic_max, audio::mic_level());
        spk_max = std::max(spk_max, audio::out_level());
        if (now - last_meter >= 480) {
            ESP_LOGI(TAG, "XLmeter %s phase=%d voice=%d duplex=%d mute=%d cap=%d feed=%d mic=%d spk=%d vol=%d",
                     provider::active().id(), (int)s_phase, (int)botlink::voice_call(), (int)audio::duplex(),
                     (int)s_muted, (int)audio::capturing(), (int)s_mic_open.load(), (int)(100 * mic_max),
                     (int)(100 * spk_max), audio::volume());
            last_meter = now;
            mic_max = spk_max = 0;
        }
    } else {
        mic_max = spk_max = 0;
    }
#endif
    // Turn completion: the bot is done and the speaker has drained.
    if ((s_phase == Phase::Speak || s_phase == Phase::Think) && s_turn && s_turn_done && !audio::playing()) {
        if (s_spoke) {
            end_turn();
        } else {
            std::string done = s_bot.name + " has nothing to say";
            fail(done.c_str());
        }
    }
    if (s_convo && s_phase == Phase::Idle) convo_close();
    if (s_phase == Phase::Idle && s_pending_roster) {
        std::vector<Bot>* r = s_pending_roster;
        s_pending_roster = nullptr;
        apply_roster(s_pending_prov, r);
    }
    if (s_sync_wanted.exchange(false)) {
        s_synced_providers.erase(provider::active().id());
        s_sync_started = false;
    }
    // (Not while another sync runs: switching assistants during one would lose the new assistant's.)
    if (!s_sync_started && !s_syncing.load() && net::connected() && provider::active().linked()) {
        s_sync_started = true;
        s_synced_providers.insert(provider::active().id());
        start_sync();
    }
    // An assistant another's sign-in signed in (they share the account): its bots, once no other sync runs.
    if (!s_sync_queue.empty() && !s_syncing.load() && net::connected()) {
        provider::Provider* q = s_sync_queue.front();
        s_sync_queue.erase(s_sync_queue.begin());
        if (q->linked()) {
            if (q == &provider::active()) s_sync_started = true;
            s_synced_providers.insert(q->id());
            start_sync(q);
        }
    }
    ext::gate_tick(s_phase == Phase::Idle, s_call_open.load(), net::connected());
    // The window counts from when the voice call is up and set up: on a slow link setup took longer than the
    // window, the puck stopped listening before the call could hear anything, and nothing was ever sent.
    const bool call_setting_up = s_phase == Phase::Listen && !s_heard && botlink::voice_call() && !botlink::call_ready();
    if (call_setting_up) s_listen_deadline = now + s_listen_window;
    if (s_ring_connecting && !call_setting_up) ring_connecting(false);  // it can hear, or it failed or ended
    // Sending: the puck heard you stop and what you said is still going up (a weak link). The face shows three dots
    // filling as it does, so you know it's on its way; the server's end of speech then turns them into Think. And
    // the puck doesn't stop listening while your words are still on their way.
    if (s_phase == Phase::Listen) {
        const float p = botlink::send_progress();
        if ((p < 0) != (s_send_shown < 0) || std::fabs(p - s_send_shown) >= 0.04f) {
            if (p >= 0 && s_send_shown < 0) ESP_LOGI(TAG, "sending: you stopped talking, %d%% of it is up", (int)(p * 100));
            if (p >= 1 && s_send_shown >= 0 && s_send_shown < 1) ESP_LOGI(TAG, "sending: all of it is up");
            s_send_shown = p;
            with_ui([p] { ui::set_sending(p); });
        }
        if (!s_heard && s_send_shown >= 0 && s_send_shown < 1) s_listen_deadline = now + s_listen_window;
    }
    if (s_phase == Phase::Listen && !s_heard && now > s_listen_deadline) {  // nobody spoke: it is over
        go_idle();
        sound(audio::Earcon::End);
    }
    if (s_phase == Phase::Think && s_turn && !s_turn_done && now - s_think_at > THINK_QUIET_MS) {
        stop_turn();
        fail("No reply, try again");
    }
    if (s_phase == Phase::Idle && s_layout_reset_at && now > s_layout_reset_at) reset_view();
    if (s_error_at) {  // read: a touch since it came up (not the one that brought it) takes it away
        uint32_t idle = 0;
        with_ui([&] { idle = lv_display_get_inactive_time(nullptr); });
        if (idle + 100 < now - s_error_at) s_status_hide_at = now - 1;  // goes just below
    }
    if (s_status_hide_at && now > s_status_hide_at) {
        s_status_hide_at = s_error_at = 0;
        const std::string hint = s_phase == Phase::Idle ? idle_hint() : "";
        with_ui([&] { ui::set_status(hint); });
    }

    // Screen dimming, then sleep: dim after 2 min; screen off and light sleep after light_sleep_min (screen off at
    // 10 min if that's never); deep sleep after deep_sleep_min (0 = never), all counted from the last touch.
    const uint32_t sleep_now = now_ms();  // first_minutes() may have woken the screen during this tick
    if (s_phase != Phase::Idle) s_last_touch = sleep_now;
    const uint32_t inactive = sleep_now - s_last_touch;
    const Settings& st = settings::get();
    uint32_t off_ms = (ext::has_sleep() && st.light_sleep_min > 0) ? (uint32_t)st.light_sleep_min * 60000u : OFF_MS;
    off_ms = ext::screen_off_ms(off_ms);
    if (board::HAS_SCREEN && s_dim == 0 && inactive > std::min(DIM_MS, off_ms)) dim_screen();
    // On the cable, with only the home screen on it, an extension may keep it dim for a while instead of dark.
    const bool may_rest_dim = board::on_cable() && !lock_enabled() && s_phase == Phase::Idle &&
                              s_notice == Notice::None && !s_standby;
    if (s_dim == 1 && inactive > off_ms) {
        s_dim = 2;
        s_off_at = sleep_now;
        s_rest_dim_ms = 0;
        s_rest_dim = may_rest_dim && ext::rest_dim_begin(&s_rest_dim_ms);
        board::set_brightness(s_rest_dim ? std::min(REST_DIM_BRIGHTNESS, st.brightness) : 0);
    }
    if (s_rest_dim && (sleep_now - s_off_at > s_rest_dim_ms || !may_rest_dim || s_dim != 2 || !ext::rest_dim_wanted())) {
        s_rest_dim = false;
        ext::rest_dim_end();
        if (s_dim == 2) board::set_brightness(0);
    }
    if (s_standby_dark_at && sleep_now >= s_standby_dark_at) standby_dark();
    if (s_dim == 2) lock_if_due();
    if (s_locked && !screenlock::on()) unlock("the lock was turned off");  // from the setup page, with the PIN
    if (screenlock::pending_ms()) start_confirm();                         // a PIN set on the setup page
    else if (s_confirming) end_confirm(false);                             // its minute is up
    if (settingslock::pending_ms()) start_sl_confirm();                    // a settings PIN set on the setup page
    else if (s_sl_confirming) end_sl_confirm(false);
    if (s_owner_open && s_dim) relock_owner("the screen dimmed");
    // Locked for guests: 2 minutes with nobody talking ends an open call, so the next guest starts a new conversation
    // (doc/settings-lock.md). Standby and sleep hang up already.
    if (guest() && s_phase == Phase::Idle && s_call_open && now - s_last_touch > CONVO_QUIET_MS) {
        ESP_LOGI(TAG, "settings lock: 2 minutes idle, the call ends for the next guest");
        botlink::hang_up();
        reset_view();
    }
    if (s_owner_open && !settingslock::on()) s_owner_open = false;      // turned off on the setup page
    {
        static bool was_guest = false;  // turned on or off on the setup page: the quick panel follows
        if (guest() != was_guest) {
            was_guest = guest();
            update_quick();
        }
    }
    if (board::HAS_SCREEN && ext::has_sleep()) {
        if (s_dozing) {
            // Something to show or say (the bot speaks up on its own, a task answer), or a touch/quick BOOT tap: wake up.
            const bool touched = board::touch_woke();
            const bool quick_boot = board::boot_woke() && !board::boot_button_down() && !s_boot_down_at;
            if (touched || quick_boot || s_phase != Phase::Idle || audio::playing()) {
                if (touched) s_ignore_tap_until = sleep_now + 800;
                ESP_LOGI(TAG, "light sleep: woken by %s", touched ? "a tap" : quick_boot ? "BOOT" : "the bot");
                wake_screen();
                if (quick_boot) arm_second_click();
            } else if (board::on_cable()) {
                ESP_LOGI(TAG, "light sleep: cable connected");
                doze_exit();
                board::set_brightness(0);
            }
        } else if (s_dim == 2 && !s_standby_dark_at && st.light_sleep_min > 0 && can_sleep()) {
            doze_enter();
        }
        if (st.deep_sleep_min > 0 && now_ms() - s_last_touch > (uint32_t)st.deep_sleep_min * 60000u && can_sleep() &&
            !board::on_cable() && !botlink::work_pending())
            deep_sleep();
    }

    if (board::HAS_SCREEN && s_second_click_until && !s_boot_down_at && (int32_t)(now - s_second_click_until) >= 0)
        s_second_click_until = 0;

    // A one-second hold hangs up. Keep holding to open setup.
    if (board::boot_button_down()) {
        if (!s_boot_down_at) {
            s_boot_down_at = now;
            s_boot_in_call = s_phase != Phase::Idle;
        }
        const uint32_t held = now - s_boot_down_at;
        if (s_boot_in_call && !s_boot_hung) {
            if (held >= BOOT_HANG_MS) {
                s_boot_hung = true;
                with_ui([] { ui::set_call_hold(-1); });
                ESP_LOGI(TAG, "BOOT held: hang up");
                if (s_phase != Phase::Idle) on_action(ui::Action::HangUp);
            } else if (held >= BOOT_HOLD_SHOWN_MS) {
                const float p = (float)(held - BOOT_HOLD_SHOWN_MS) / (BOOT_HANG_MS - BOOT_HOLD_SHOWN_MS);
                with_ui([p] { ui::set_call_hold(p); });
            }
        } else if ((!s_boot_in_call || !board::HAS_SCREEN) && !s_boot_long && held >= BOOT_SETUP_SHOWN_MS && held < BOOT_SETUP_MS) {
            wake_screen();
            if (!keypad_up()) {
                const uint32_t from = s_boot_in_call ? BOOT_HANG_MS : BOOT_SETUP_SHOWN_MS;
                const float p = (float)(held - from) / (BOOT_SETUP_MS - from);
                with_ui([p] { ui::set_boot_hold(p); });
            }
        }
        if (held >= BOOT_SETUP_SHOWN_MS) s_second_click_until = 0;
        if (!s_boot_long && held >= BOOT_SETUP_MS) {
            s_boot_long = true;
            with_ui([] { ui::set_boot_hold(-1); });
            if (!board::HAS_SCREEN) sound(audio::Earcon::Tick);  // the ring's arc got there: let go
            wake_screen();
            if (keypad_up()) {
                ESP_LOGI(TAG, "BOOT held: locked, no setup page");
            } else if (guest()) {  // the owner's one way in on the puck, whatever the guests may change
                ESP_LOGI(TAG, "BOOT held: the settings PIN, then the setup page");
                open_sl_keypad(AfterPin::SetupQr);
            } else {
                ESP_LOGI(TAG, "BOOT held: setup page");
                show_setup_page_qr();
            }
        }
    } else if (s_boot_down_at) {
        const uint32_t held = now - s_boot_down_at;
        if (s_boot_in_call) with_ui([] { ui::set_call_hold(-1); });
        if (!s_boot_in_call || !board::HAS_SCREEN) with_ui([] { ui::set_boot_hold(-1); });
        const bool gave_up = s_boot_in_call ? held >= BOOT_HOLD_SHOWN_MS : held >= BOOT_SETUP_SHOWN_MS;
        if (gave_up && !s_boot_long && !s_boot_hung) {
            s_second_click_until = 0;
            ESP_LOGI(TAG, "BOOT: let go before %s", s_boot_in_call ? "hanging up" : "setup");
        }
        if (!s_boot_long && !s_boot_hung && !gave_up && (held > 30 || s_dozing)) boot_press();  // short press
        s_boot_down_at = 0;
        s_boot_long = s_boot_in_call = s_boot_hung = false;
    }
}

uint32_t doze_wait_ms() {
    uint32_t next = 60000;
    const uint32_t now = now_ms();
    if (!s_locked && s_off_at && lock_enabled()) {
        const uint32_t due = (uint32_t)screenlock::after_min() * 60000u;
        const uint32_t elapsed = now - s_off_at;
        next = std::min(next, elapsed >= due ? 100u : due - elapsed);
    }
    const Settings& st = settings::get();
    if (st.deep_sleep_min > 0 && !board::on_cable()) {
        const uint32_t due = (uint32_t)st.deep_sleep_min * 60000u;
        const uint32_t elapsed = now - s_last_touch;
        next = std::min(next, elapsed >= due ? 100u : due - elapsed);
    }
    return std::clamp<uint32_t>(next, 100, 60000);
}

void app_task(void*) {
#ifdef ESP_PLATFORM
    bool idle_mem_logged = false;
    const uint32_t idle_mem_at = now_ms() + 2000;
#endif
    while (true) {
#ifdef ESP_PLATFORM
        if (!idle_mem_logged && (int32_t)(now_ms() - idle_mem_at) >= 0) {
            idle_mem_logged = true;
            constexpr uint32_t INT_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
            constexpr uint32_t DMA_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
            ESP_LOGI(TAG, "mem [idle]: internal free %u B (largest %u B, min %u B), dma free %u B (largest %u B)",
                     (unsigned)heap_caps_get_free_size(INT_CAPS), (unsigned)heap_caps_get_largest_free_block(INT_CAPS),
                     (unsigned)heap_caps_get_minimum_free_size(INT_CAPS), (unsigned)heap_caps_get_free_size(DMA_CAPS),
                     (unsigned)heap_caps_get_largest_free_block(DMA_CAPS));
        }
#endif
        Ev* e = nullptr;
        // Light sleep: wait until an event (touch/BOOT ISR, bot, net, portal) or the next timed deadline (up to 60 s).
        const uint32_t wait_ms = (s_dozing && !s_boot_down_at) ? doze_wait_ms() : 20;
        if (xQueueReceive(s_q, &e, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
            handle(e);
            // Drain bursts (transcript deltas) before the next tick.
            while (xQueueReceive(s_q, &e, 0) == pdTRUE) handle(e);
        }
        tick();
    }
}

// --------------------------------------------------- callbacks from others ---

void bl_handler(botlink::Event* ev) {
    Ev* e = new Ev{Ev::Link};
    e->bl = ev;
    post(e);
}

void run_on_app(const std::function<void()>& fn) {
    if (xTaskGetCurrentTaskHandle() == s_task) {
        fn();
        return;
    }
    Ev* e = new Ev{Ev::Call};
    e->fn = &fn;
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    e->done = done;
    xQueueSend(s_q, &e, portMAX_DELAY);
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
}

void rebuild_home(bool jump_to_active) {
    stop_turn();
    audio::set_capture(false);
    s_phase = Phase::Idle;

    int prev_page = 0;
    with_ui([&] { prev_page = ui::page(); });
    const std::string prev_prov =
        (!s_home.empty() && prev_page >= 0 && prev_page < (int)s_home.size() && s_home[prev_page].prov)
            ? std::string(s_home[prev_page].prov->id())
            : std::string(provider::active().id());
    const std::string prev_bot = s_bot.remote_id;

    std::vector<HomeEntry> next;
    for (provider::Provider* p : provider::by_name()) {
        if (allowed(*p) && home_linked(*p)) append_provider_pages(*p, false, &next);
    }
    provider::Provider& act = provider::active();
    const bool act_present =
        std::any_of(next.begin(), next.end(), [&](const HomeEntry& e) { return e.prov == &act; });
    if (next.empty() || (jump_to_active && !act_present)) {
        append_provider_pages(act, true, &next);
    }

    int target = -1;
    if (jump_to_active) {
        if (!prev_bot.empty()) {
            for (int i = 0; i < (int)next.size(); i++) {
                if (next[i].prov == &act && next[i].bot.remote_id == prev_bot) {
                    target = i;
                    break;
                }
            }
        }
        if (target < 0) {
            for (int i = 0; i < (int)next.size(); i++) {
                if (next[i].prov == &act) {
                    target = i;
                    break;
                }
            }
        }
    } else {
        if (!prev_bot.empty()) {
            for (int i = 0; i < (int)next.size(); i++) {
                if (next[i].prov && next[i].prov->id() == prev_prov && next[i].bot.remote_id == prev_bot) {
                    target = i;
                    break;
                }
            }
        }
        if (target < 0) {
            for (int i = 0; i < (int)next.size(); i++) {
                if (next[i].prov == &act) {
                    target = i;
                    break;
                }
            }
        }
    }
    if (target < 0) target = std::clamp(prev_page, 0, (int)next.size() - 1);

    s_home = std::move(next);
    if (!s_home.empty() && s_home[target].prov && s_home[target].prov != &provider::active()) {
        Settings& st = settings::get();
        st.provider = s_home[target].prov->id();
        settings::save();
        bots::use(s_home[target].prov->roster_key());
    }
    s_shown_provider = settings::get().provider;
    s_shown_view = all_views_key();

    load_home_photos(target);
    std::vector<ui::PageSpec> specs;
    specs.reserve(s_home.size());
    for (const HomeEntry& e : s_home) specs.push_back(e.spec);
    with_ui([&] { ui::build(specs, target); });
    select_bot(target);
    reset_view();
    update_quick();
    update_settings_view();  // Show words, the voices
}

void on_bots_changed() { rebuild_home(false); }

// Another provider was picked (setup page, the chooser, the quick panel): hang up the old one's call, swap to the new
// one's roster (each keeps its own) and jump to its page, syncing its bots if it is signed in.
void switch_provider() {
    provider::Provider& p = provider::active();
    ESP_LOGI(TAG, "assistant: %s", p.name());
    stop_turn();
    botlink::hang_up();
    audio::flush();
    delete s_pending_roster;
    s_pending_roster = nullptr;
    s_pending_prov = nullptr;
    bots::use(p.roster_key());
    s_sync_started = false;  // the next tick syncs the new provider once it's signed in and online
    rebuild_home(true);
}

// Assistant p is the one in use from now on (the setting `provider`), with its own roster and screen.
void use_assistant(provider::Provider& p) {
    Settings& st = settings::get();
    if (st.provider == p.id()) return;
    st.provider = p.id();
    settings::save();
    s_shown_provider = st.provider;
    s_shown_view = all_views_key();
    switch_provider();
}

// An assistant picked (the chooser, the quick panel, the settings' Assistant page), by its state (state_of). Active:
// the puck switches to it (the setting `provider`). Otherwise the one in use stays, and the settings give way to the
// setup page's QR: to set it up, or to what the access gate asks first (ext::gate_show_locked).
void pick_assistant(int index) {
    const auto all = choosable();
    if (index < 0 || index >= (int)all.size()) return;
    provider::Provider* p = all[index];
    with_ui([] { ui::hide_assistants(); });
    if (allowed(*p) && linked(*p)) {
        use_assistant(*p);
        return;
    }
    with_ui([] { ui::close_settings(); });
    if (allowed(*p)) set_up(*p);
    else show_locked(*p);
}

void on_settings_changed(bool, bool) {
    const Settings& st = settings::get();
    if (st.provider != s_shown_provider) {
        s_shown_provider = st.provider;
        s_shown_view = all_views_key();
        switch_provider();
    } else if (all_views_key() != s_shown_view) {
        s_shown_view = all_views_key();
        rebuild_home(false);  // switch between bot pages and Jarvis HUD, or reflect newly configured assistants
    } else if (jarvis() && have_bot()) {
        s_bot.voice = provider::active().voice(s_bot);  // next turn speaks with the new voice
    }
    apply_brightness();
    with_ui([sz = st.text_size] { ui::set_text_size(sz); });
    audio::set_volume(st.volume);
    audio::set_mic_gain(st.mic_gain);
    audio::set_talk_over(st.talk_over);
    net::apply_timezone(st.tz);
    refresh_notice();
    settle_setup_qr();  // a key saved on the setup page set an assistant up
    settle_in_use();
    update_quick();
    update_settings_view();
}

void on_net_state() { post(new Ev{Ev::NetState}); }

// What a sign-in runs: a provider's or an external flow's.
struct SignIn {
    std::string id, name;  // its key in s_links; "<name> linked"
    std::function<bool(provider::Link*)> begin;
    std::function<provider::LinkResult(provider::Link&, const std::function<bool()>&)> wait;
    std::function<void(provider::Link&)> done;  // signed in (app task): keeps it, and what follows from it
};

// Assistants that share an account: signing in to one signs in the others, and their bots sync too, each in its turn
// (app task). signed_out_besides() before p's sign-in is kept, sync_signed_in_with() after it.
std::vector<provider::Provider*> signed_out_besides(provider::Provider& p) {
    std::vector<provider::Provider*> out;
    for (provider::Provider* q : provider::all())
        if (q != &p && !q->linked()) out.push_back(q);
    return out;
}

void sync_signed_in_with(const std::vector<provider::Provider*>& were_out) {
    for (provider::Provider* q : were_out) {
        if (!q->linked() || std::find(s_sync_queue.begin(), s_sync_queue.end(), q) != s_sync_queue.end()) continue;
        ESP_LOGI(TAG, "%s is signed in too: its bots sync next", q->name());
        s_sync_queue.push_back(q);
    }
}

SignIn sign_in_of(provider::Provider& p) {
    return {p.id(), p.name(),
            [&p](provider::Link* l) { return p.link_begin(l); },
            [&p](provider::Link& l, const std::function<bool()>& go) { return p.link_wait(l, go); },
            [&p](provider::Link& l) {
                const std::vector<provider::Provider*> were_out = signed_out_besides(p);
                p.link_store(l);
                settle_setup_qr();
                settle_in_use();
                rebuild_home(false);
                if (&p == &provider::active()) s_sync_started = true;
                s_synced_providers.insert(p.id());
                start_sync(&p);  // its bots, in use or not (its page in the setup portal shows them)
                sync_signed_in_with(were_out);
            }};
}

struct LoginJob {
    SignIn who;
    provider::Link link;
    uint32_t gen;
};

void login_task(void* arg) {
    auto* job = static_cast<LoginJob*>(arg);
    const SignIn& who = job->who;
    const uint32_t gen = job->gen;
    const provider::LinkResult r = who.wait(job->link, [gen] { return s_login_gen == gen; });
    if (s_login_gen == gen) {
        run_on_app([&] {
            if (s_login_gen != gen) return;  // cancelled while we waited for the app task
            if (r == provider::LinkResult::Ok) {
                set_login(who.id, "idle");
                who.done(job->link);
                set_status(who.name + " linked", 4000);
                ring_blink(ring::Blink::Ok);
            } else {
                set_login(who.id, r == provider::LinkResult::Denied ? "denied" : "failed");
                show_error(who.name + " sign-in failed");
            }
        });
    }
    delete job;
    vTaskDeleteWithCaps(nullptr);  // its stack is in PSRAM
}

// Starts a sign-in for the setup page (the HTTP task): its code from the service, which the page shows with its link
// (set_login), then login_task follows it. The puck's screen stays as it is.
bool start_login(SignIn who, std::string* err) {
    const uint32_t gen = ++s_login_gen;
    const std::string id = who.id;
    auto* job = new LoginJob{std::move(who), {}, gen};
    net::keep_radio_awake(30);  // a code takes seconds when the radio was dozing (power saving) on a weak signal
    if (!job->who.begin(&job->link)) {
        delete job;
        set_login(id, "failed");
        *err = "couldn't start the sign-in";
        return false;
    }
    set_login(id, "waiting", job->link.url, job->link.code);
    if (!job->link.prompt.empty()) {
        std::lock_guard<std::mutex> l(s_links_mu);
        s_links[id].prompt = job->link.prompt;
    }
    if (xTaskCreatePinnedToCoreWithCaps(login_task, "login", 10 * 1024, job, 3, nullptr, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete job;
        set_login(id, "failed");
        *err = "out of memory";
        return false;
    }
    return true;
}

// The sign-in under way is given up: the setup page's Cancel.
void cancel_login(const std::string& id) {
    ++s_login_gen;
    set_login(id, "idle");
}

// Portal actions for provider p (HTTP task, or the app task for a tap): login | cancel | sync | unlink | email | paste.
bool link_action(provider::Provider& p, const std::string& action, std::string* err, const std::string& value) {
    if (action == "email") {  // a provider that signs in by email (link_with_email): send it, then paste
        ++s_login_gen;
        std::string why;
        if (!p.link_with_email() || !p.link_email(value, &why)) {  // blocking
            set_login(p, "failed");
            *err = why.empty() ? "couldn't send the email" : why;
            return false;
        }
        set_login(p, "email_sent", "", value);  // the page asks for what the email gives (code: the address)
        return true;
    }
    if (action == "paste") {  // something pasted on the setup page (link_with_paste, or after link_email)
        ++s_login_gen;
        std::string why;
        std::vector<provider::Provider*> were_out;
        run_on_app([&] { were_out = signed_out_besides(p); });
        if (!(p.link_with_paste() || p.link_with_email()) || !p.link_paste(value, &why)) {  // blocking: checks it
            if (!p.link_with_email()) set_login(p, "failed");  // by email: the code step stays, to try again
            *err = why.empty() ? "sign-in failed" : why;
            return false;
        }
        run_on_app([&] {
            set_login(p, "idle");
            settle_setup_qr();
            settle_in_use();
            rebuild_home(false);
            if (&p == &provider::active()) s_sync_started = true;
            s_synced_providers.insert(p.id());
            start_sync(&p);  // its bots, in use or not (its page in the setup portal shows them)
            sync_signed_in_with(were_out);
            set_status(std::string(p.name()) + " linked", 4000);
            ring_blink(ring::Blink::Ok);
        });
        return true;
    }
    if (action == "login") return start_login(sign_in_of(p), err);
    if (action == "cancel") {
        cancel_login(p.id());
        return true;
    }
    if (action == "sync") {
        bool linked = false;
        run_on_app([&] { linked = p.linked(); });
        if (!linked) {
            *err = std::string("Sign in to ") + p.name() + " first";
            return false;
        }
        start_sync(&p);  // in use or not: each keeps its own roster
        return true;
    }
    if (action == "unlink") {
        ++s_login_gen;
        run_on_app([&] {
            const bool on = &p == &provider::active();
            if (on) {
                stop_turn();
                botlink::hang_up();
                audio::flush();
            }
            p.unlink();
            s_synced_providers.erase(p.id());
            if (on) bots::replace({});
            else bots::replace_for(p.roster_key(), {});
            if (s_pending_prov == &p) {
                delete s_pending_roster;
                s_pending_roster = nullptr;
                s_pending_prov = nullptr;
            }
            rebuild_home(false);
            settle_in_use();  // the one in use was given up: another set up one, if any
        });
        set_login(p, "idle");
        set_sync(p, "idle");
        return true;
    }
    *err = "unknown action";
    return false;
}

void on_gate_changed() {
    if (provider::Provider* to = in_place_of(provider::active())) use_assistant(*to);
    else if (all_views_key() != s_shown_view) rebuild_home(false);
    settle_setup_qr();
    update_quick();
    update_settings_view();
    if (s_phase == Phase::Idle) reset_view();
}

// Provider p's sign-in and sync for the setup page. Called on the app task.
std::string link_state_json(provider::Provider& p) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "linked", p.linked());
    int remote = 0;
    if (&p == &provider::active())
        for (const auto& b : bots::all()) remote += !b.remote_id.empty();
    cJSON_AddNumberToObject(o, "bots", remote);
    {
        std::lock_guard<std::mutex> l(s_links_mu);
        const LinkState& s = s_links[p.id()];
        cJSON_AddStringToObject(o, "login", s.login.c_str());
        if (!s.url.empty()) cJSON_AddStringToObject(o, "url", s.url.c_str());
        if (!s.code.empty()) cJSON_AddStringToObject(o, "code", s.code.c_str());
        if (!s.prompt.empty()) cJSON_AddStringToObject(o, "prompt", s.prompt.c_str());
        cJSON_AddStringToObject(o, "sync", s.sync.c_str());
        if (!s.sync_msg.empty()) cJSON_AddStringToObject(o, "sync_msg", s.sync_msg.c_str());
        cJSON_AddNumberToObject(o, "available", s.synced);
    }
    if (cJSON* extra = cJSON_Parse(p.link_extra_json().c_str())) {
        cJSON* item = extra->child;
        while (item) {
            cJSON* next = item->next;
            cJSON_AddItemToObject(o, item->string, cJSON_DetachItemViaPointer(extra, item));
            item = next;
        }
        cJSON_Delete(extra);
    }
    char* txt = cJSON_PrintUnformatted(o);
    std::string out = txt ? txt : "{}";
    cJSON_free(txt);
    cJSON_Delete(o);
    return out;
}

// /api/<provider>: that provider's account card on the setup page.
std::string portal_link_state(const char* id) {
    if (std::string out; ext::handle_extra_account_state(id, &out)) return out;
    provider::Provider* p = provider::find(id);
    return p ? link_state_json(*p) : std::string("{}");
}
bool portal_link_action(const char* id, const std::string& action, const std::string& value, std::string* err) {
    if (ext::is_extra_account_id(id ? id : "")) return ext::handle_extra_account_action(id, action, value, err);
    provider::Provider* p = provider::find(id);
    if (!p) {
        *err = "not in this build";
        return false;
    }
    return link_action(*p, action, err, value);
}

// GET /api/state's "setup_intent": what the setup page's QR on the screen was asked for, while it is up. "": nothing.
std::string portal_setup_intent() {
    if (s_notice != Notice::Page || s_setup_for == app::SetupFor::Page) return {};
    static const char* kinds[] = {"", "signin", "configure", "buy"};
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "kind", kinds[(int)s_setup_for]);
    if (!s_setup_provider.empty()) cJSON_AddStringToObject(o, "provider", s_setup_provider.c_str());
    char* txt = cJSON_PrintUnformatted(o);
    std::string out = txt ? txt : "";
    cJSON_free(txt);
    cJSON_Delete(o);
    return out;
}

}  // namespace

namespace app {

void start(bool setup_mode) {
    audio::set_mic_gain(settings::get().mic_gain);
    audio::set_talk_over(settings::get().talk_over);
    s_q = xQueueCreate(96, sizeof(Ev*));
    board::set_wake_cb(on_wake_isr);
    s_shown_view = all_views_key();
    s_shown_provider = settings::get().provider;
    bots::use(provider::active().roster_key());  // the active provider's roster (bots::load read the default's)
    load_last_agent();
    s_last_touch = now_ms();
    if (ext::has_sleep() && *board::woke_by()) {
        ESP_LOGI(TAG, "woke from deep sleep (%s)", board::woke_by());
        if (strcmp(board::woke_by(), "button") == 0) arm_second_click();
    }

    ui::Callbacks cb{};
    cb.on_page = [](int i) {
        Ev* e = new Ev{Ev::Page};
        e->i = i;
        post(e);
    };
    cb.on_tap = [] { post(new Ev{Ev::Tap}); };
    cb.on_long_press = [] { post(new Ev{Ev::LongPress}); };
    cb.on_volume = [](int v) {
        Ev* e = new Ev{Ev::Volume};
        e->i = v;
        post(e);
    };
    cb.on_brightness = [](int v) {
        Ev* e = new Ev{Ev::Brightness};
        e->i = v;
        post(e);
    };
    cb.on_save = [] { post(new Ev{Ev::Save}); };
    cb.on_action = [](ui::Action a) {
        Ev* e = new Ev{Ev::Action};
        e->i = (int)a;
        post(e);
    };
    cb.on_setting = [](ui::Setting s, int v) {
        Ev* e = new Ev{Ev::Setting};
        e->setting = s;
        e->i = v;
        post(e);
    };
    cb.on_assistant = [](int i) {
        Ev* e = new Ev{Ev::Assistant};
        e->i = i;
        post(e);
    };
    cb.on_tutorial = [] { post(new Ev{Ev::Tutorial}); };
    cb.on_panel_labels = [] { post(new Ev{Ev::PanelLabels}); };
    cb.on_lock_touch = [] { post(new Ev{Ev::LockTouch}); };
    cb.on_pin_key = [] { post(new Ev{Ev::PinKey}); };
    cb.on_pin = [](const std::string& pin) {
        Ev* e = new Ev{Ev::Pin};
        e->text = pin;
        post(e);
    };
    cb.on_answer = [](bool yes) {
        Ev* e = new Ev{Ev::Answer};
        e->i = yes;
        post(e);
    };
    screenlock::init();
    settingslock::init();
    with_ui([&] {
        ui::set_text_size(settings::get().text_size);
        ui::init(cb);
    });
    rebuild_home(true);
    update_levels();  // and what the quick panel shows
    if (lock_enabled()) lock_now("at start");
    // A setup an extension drives across a restart (an update over the cable): its steps from the first frame, not the
    // home screen for the moment until the first tick asks for them.
    update_steps();

    botlink::init(bl_handler);
    audio::set_mic_sink(mic_sink, nullptr);

    xTaskCreatePinnedToCoreWithCaps(app_task, "app", 12 * 1024, nullptr, 5, &s_task, 0,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    net::Callbacks ncb{};
    ncb.run_on_app = ::run_on_app;
    ncb.bots_changed = on_bots_changed;
    ncb.settings_changed = on_settings_changed;
    ncb.state_changed = on_net_state;
    ncb.busy = [] { return s_phase != Phase::Idle; };
    ncb.radio_busy = [] { return s_phase != Phase::Idle || s_call_open.load(); };
    ncb.link_state = portal_link_state;
    ncb.link_action = portal_link_action;
    ncb.setup_intent = portal_setup_intent;
    net::start(setup_mode, ncb);
    ext::on_net_started(ncb);
}

void run_on_app(const std::function<void()>& fn) { ::run_on_app(fn); }

void request_sync() { s_sync_wanted = true; }  // the app's next tick syncs, once no other sync runs

CallCheck check_call(uint32_t timeout_ms, const std::function<void(bool)>& waiting) {
    CallCheck r;
    uint32_t id = 0;
    // No bot yet while the bots sync (right after a sign-in or a restart): the check waits for that sync, and when it
    // ends with none, syncs once more, rather than say there's no bot before the list is in.
    bool resynced = false, waited = false;
    for (const uint32_t t0 = now_ms(); now_ms() - t0 < 25000; vTaskDelay(pdMS_TO_TICKS(200))) {
        bool wait = false;
        ::run_on_app([&] {
            if (provider::Provider* other = in_place_of(provider::active())) use_assistant(*other);
            provider::Provider& p = provider::active();
            if (have_bot() || !net::connected() || !allowed(p) || !linked(p)) return;
            if (s_syncing.load() || !s_sync_started || s_sync_wanted.load() || s_pending_roster) wait = true;
            else if (!resynced) resynced = wait = true, request_sync();
        });
        if (!wait) break;
        if (!waited && waiting) waiting(true);
        waited = true;
    }
    if (waited && waiting) waiting(false);
    ::run_on_app([&] {
        if (provider::Provider* other = in_place_of(provider::active())) use_assistant(*other);
        provider::Provider& p = provider::active();
        r.assistant = p.id();
        if (!net::connected()) r.error = "The puk isn't on Wi-Fi";
        else if (s_standby || keypad_up()) r.busy = true, r.error = s_standby ? "The puk is in standby" : "The puk is locked";
        else if (s_phase != Phase::Idle || s_turn) r.busy = true, r.error = "A conversation is on";
        else if (!allowed(p)) r.error = std::string(p.name()) + " isn't turned on for this puk";
        else if (!linked(p)) r.error = std::string("Sign in to ") + p.name();
        else if (!have_bot()) r.error = p.no_assistant_hint();
        else {
            wake_screen();  // as a tap: the audio is on again after a light sleep
            r.bot = s_bot.name;
            id = botlink::check_begin(s_bot, &r.error);
            if (!id && botlink::current()) r.busy = true;
        }
    });
    if (!id) return r;
    const uint32_t t0 = now_ms();
    botlink::Check st = botlink::Check::Pending;
    while (st == botlink::Check::Pending && now_ms() - t0 < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        st = botlink::check_state(id, &r.error, &r.auth);
    }
    r.ms = now_ms() - t0;
    ::run_on_app([&] { botlink::check_end(id); });
    if (st == botlink::Check::Ready) r.ok = true;
    else if (st == botlink::Check::Gone) r.busy = true, r.error = "A conversation started";
    else if (st == botlink::Check::Pending) r.error = "The call took too long to set up";
    else if (r.error.empty()) r.error = "Couldn't start the voice call";
    ESP_LOGI(TAG, "call check: %s in %u ms%s%s", r.ok ? "ready" : "not ready", (unsigned)r.ms, r.error.empty() ? "" : ": ",
             r.error.c_str());
    return r;
}

void post_ext(int code) {
    Ev* e = new Ev{Ev::Ext};
    e->i = code;
    post(e);
}

std::vector<std::string> home_pages() {
    std::vector<std::string> ids;
    ids.reserve(s_home.size());
    for (const HomeEntry& e : s_home) ids.push_back(e.spec.scene == ui::Scene::Bots ? e.spec.id : std::string());
    return ids;
}

int home_page() { return s_shown; }

bool wake_quietly() {
    if (!s_dim || s_phase != Phase::Idle || s_notice != Notice::None || s_standby) return false;
    return wake_screen(false);
}

bool may_chime() { return settings::get().sounds && s_phase == Phase::Idle && !audio::capturing() && !s_dozing; }

bool dozing() { return s_dozing; }

void refresh_settings_view() { update_settings_view(); }

bool start_external_login(ExternalSignIn flow, std::string* err) {
    std::string local_err;
    if (!err) err = &local_err;
    return start_login(SignIn{std::move(flow.id), std::move(flow.name), std::move(flow.begin),
                              std::move(flow.wait), std::move(flow.done)},
                       err);
}

void cancel_external_login(const char* id) { cancel_login(id ? id : ""); }

void set_external_sync(const char* id, const char* state, const char* msg) {
    set_sync(id ? id : "", state ? state : "idle", msg ? msg : "");
}

ExternalLinkStatus external_link_status(const char* id) {
    ExternalLinkStatus out;
    std::lock_guard<std::mutex> l(s_links_mu);
    auto it = s_links.find(id ? id : "");
    if (it != s_links.end()) {
        out.login = it->second.login;
        out.url = it->second.url;
        out.code = it->second.code;
        out.sync = it->second.sync;
        out.sync_msg = it->second.sync_msg;
    }
    return out;
}

void notify_gate_changed() {
    ::run_on_app([] { on_gate_changed(); });
}

void show_notice_overlay(const std::string& title, const std::string& body, const std::string& qr,
                         const std::string& reveal) {
    ::run_on_app([&] {
        wake_screen();
        with_ui([&] { show_notice(title, body, qr, reveal); });
        apply_brightness();
    });
}

bool show_setup_qr(SetupFor what, const std::string& provider_id, const std::string& title, const std::string& body,
                   bool only_if_awake) {
    bool shown = false;
    ::run_on_app([&] {
        if (only_if_awake && (s_standby || s_dim || s_phase != Phase::Idle)) return;
        if (!net::connected()) {  // asked for: say why not
            if (!only_if_awake && net::setup_mode()) {
                show_error("Finish Wi-Fi setup first");
            } else if (!only_if_awake) {
                set_status("Connecting to Wi-Fi…", 3000);
                refuse_unseen();
            }
            return;
        }
        wake_screen();
        shown = open_setup_qr(what, provider_id, title, body);
    });
    return shown;
}

bool show_hotspot_qr() {
    bool shown = false;
    ::run_on_app([&] {
        if (s_notice != Notice::Page || s_setup_for != SetupFor::Page) return;
        ESP_LOGI(TAG, "setup page out of reach: the setup hotspot's QR instead");
        net::enter_setup();
        if (!net::setup_mode()) return;  // no hotspot here (the simulator on the PC's own network)
        s_notice = Notice::Setup;
        refresh_notice();
        shown = true;
    });
    return shown;
}

void hide_notice_overlay() {
    ::run_on_app([] {
        bool visible = false;
        with_ui([&] { visible = ui::notice_visible(); });
        if (s_notice == Notice::None && !visible) return;
        s_notice = Notice::None;
        with_ui([] { hide_notice(); });
        apply_brightness();
    });
}

void show_busy_notice(bool on, const std::string& title, const std::string& body) {
    ::run_on_app([&] { on_busy_notice(on, title, body); });
}

void show_busy_steps(const ui::Steps& steps) {
    ::run_on_app([&] {
        s_notice = Notice::Busy;
        wake_screen();
        with_ui([&] { ui::show_steps(steps); });
        apply_brightness();
    });
}

bool ask(int id, const std::string& title, const std::string& body, bool owner_only, uint32_t timeout_ms) {
    bool asked = false;
    ::run_on_app([&] {
        if (!id || s_question || s_phase != Phase::Idle || s_standby || keypad_up()) return;
        if (s_notice != Notice::None && s_notice != Notice::Page) return;  // setup, an update, the steps: they stay
        wake_screen();
        with_ui([&] {
            ext::setup_qr_hide();
            ui::close_panel();
            ui::close_settings();
            ui::hide_assistants();
            ui::show_question(title, body);
        });
        s_notice = Notice::Question;
        s_question = id;
        s_question_owner = owner_only;
        s_question_until = now_ms() + timeout_ms;
        apply_brightness();
        asked = true;
    });
    return asked;
}

void set_status_message(const std::string& text, uint32_t hide_ms) {
    ::run_on_app([&] { set_status(text, hide_ms); });
}

void show_error_message(const std::string& text) {
    ::run_on_app([&] { show_error(text); });
}

void refresh_quick() {
    ::run_on_app([] { update_quick(); });
}

void apply_view(const std::string& provider_id, const std::string& mode, const std::vector<Bot>& roster) {
    ::run_on_app([&] {
        Settings& st = settings::get();
        st.provider = provider_id;
        settings::set_value("mode", mode, false, false);
        on_settings_changed(false, false);
        bots::replace(roster);
        on_bots_changed();
    });
}

void trigger_tap() { post(new Ev{Ev::Tap}); }

void trigger_lock() {
    ::run_on_app([] { lock_now("test console"); });
}

void trigger_unlock() {
    ::run_on_app([] {
        screenlock::forgive();
        unlock("test console");
    });
}

void trigger_pin(const std::string& pin) {
    ::run_on_app([pin] { on_pin(pin); });
}

const char* lock_state() {
    const char* out = "no";
    ::run_on_app([&] { out = s_confirming ? "confirm" : s_locked ? "yes" : "no"; });
    return out;
}

const char* settings_lock_state() {
    const char* out = "off";
    ::run_on_app([&] {
        out = s_sl_confirming ? "confirm" : s_sl_keypad ? "keypad" : !settingslock::on() ? "off" : s_owner_open ? "owner" : "guest";
    });
    return out;
}

void trigger_answer(bool yes) {
    ::run_on_app([yes] { on_answer(yes); });
}

void trigger_button() {
    ::run_on_app([] { boot_press(); });
}

void trigger_sleep() {
    ::run_on_app([] { go_to_sleep(); });
}

void trigger_dim() {
    ::run_on_app([] {
        if (s_dim == 0) dim_screen();
    });
}

void trigger_action(ui::Action a) {
    ::run_on_app([a] { on_action(a); });
}

void trigger_setup_qr() {
    ::run_on_app([] { show_setup_page_qr(); });
}

void trigger_speak_up(const std::string& say) {
    ::run_on_app([&] {
        botlink::Event ev{botlink::Event::Incoming};
        ev.turn = 0x5133;
        ev.text = s_bot.remote_id;
        on_link(&ev);
        if (say.empty() || s_turn != ev.turn) return;
        botlink::Event words{botlink::Event::SayStart};  // as its first sentence starts to play
        words.turn = ev.turn;
        words.text = say;
        words.start = audio::played();
        on_link(&words);
    });
}

void mark_onboarding_seen() {
    ::run_on_app([] {
        settings::get().seen |= settings::SEEN_FIRST_WIFI | settings::SEEN_TUTORIAL;
        settings::save();
    });
}

bool apply_settings_json(const std::string& json) {
    bool ok = false;
    ::run_on_app([&] {
        bool added = false, wifi = false, key = false;
        ok = settings::apply_json(json.c_str(), &added, &wifi, &key);
        if (ok) on_settings_changed(wifi, key);
    });
    return ok;
}

bool select_bot_by_name(const std::string& name) {
    bool found = false;
    ::run_on_app([&] {
        int match = -1;
        for (int i = 0; i < (int)s_home.size(); i++) {
            if (s_home[i].prov == &provider::active() && s_home[i].bot.name == name) {
                match = i;
                break;
            }
        }
        if (match < 0) {
            for (int i = 0; i < (int)s_home.size(); i++) {
                if (s_home[i].bot.name == name || s_home[i].spec.name == name) {
                    match = i;
                    break;
                }
            }
        }
        if (match >= 0) {
            stop_turn();
            s_phase = Phase::Idle;
            audio::set_capture(false);
            audio::flush();
            provider::Provider* to = s_home[match].prov;
            if (to && to != &provider::active()) {
                botlink::hang_up();
                Settings& st = settings::get();
                st.provider = to->id();
                settings::save();
                s_shown_provider = st.provider;
                s_shown_view = all_views_key();
                bots::use(to->roster_key());
                load_home_photos(match);
            }
            with_ui([&] { ui::go_to(match, false); });
            select_bot(match);
            reset_view();
            update_quick();
            update_settings_view();
            found = true;
            return;
        }
        for (const Bot& b : bots::all()) {
            if (b.name != name) continue;
            stop_turn();
            s_phase = Phase::Idle;
            audio::set_capture(false);
            audio::flush();
            s_bot = b;
            s_bot.voice = provider::active().voice(s_bot);
            botlink::set_viewing(b.remote_id);
            reset_view();
            found = true;
            return;
        }
    });
    return found;
}

StatusSnapshot status_snapshot() {
    StatusSnapshot out;
    ::run_on_app([&] {
        static const char* names[] = {"idle", "listen", "think", "speak"};
        out.phase = names[(int)s_phase];
        out.bot = s_bot.name;
        out.screen = s_dim;
        out.call_open = botlink::call_open();
        out.news_count = s_news.size();
        out.bot_has_news = has_news(s_bot);
        out.one_chief = jarvis();
    });
    return out;
}

const char* phase_name() {
    static const char* names[] = {"idle", "listen", "think", "speak"};
    return names[(int)s_phase];
}

const char* screen_name() {
    static const char* names[] = {"on", "dim", "off"};
    return names[std::clamp(s_dim, 0, 2)];
}

const char* notice_name() {
    static const char* names[] = {"none", "setup", "update", "page", "steps", "question"};
    return names[(int)s_notice];
}

}  // namespace app
