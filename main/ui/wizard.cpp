// The settings (ui.h show_settings), opened by the quick panel's Settings or press and hold: a list of them, then one
// setting's page. They open on the list, a drum of the settings' names: a vertical swipe rolls it, the drum following
// the finger one step per 62 px, a tap on the upper or lower third steps it, and a tap on the one in the middle opens
// its page. A page is the same drum with the setting's values on it, rolled and stepped the same way; level pages
// (Volume, Brightness, Speech speed) put higher values above and lower below, with + / - marks, so tapping the upper
// third raises and the drum follows a dragging finger. A value applies
// (on_setting, which the app sends through the setup page's own path, and saves) at a tap's step and when a rolling
// finger lifts: a drag saves once. The Assistant and Wi-Fi pages only show the choice rolled to, and ask when it is
// tapped, then show "Activating" or "Joining" until the app has switched. The volume and the brightness follow the
// finger meanwhile, as the quick panel's arcs do (on_volume, on_brightness). Restart, which can't be undone, asks too.
// A question's two buttons are paint's answers, as a notice's question has them, but say what they do: Cancel, and
// Join, Switch, Set up, On your phone (a purchase), Add or Restart. During a conversation, joining a network or
// switching to another assistant ends it, and the question says so ("End call and join Office?").
// A sideways swipe, either way, goes back (go_back()): from a page to the list, from the list out of the settings.
// The chevron at the left edge says so, and a tap on it does the same, as does the top button's short press (ui.h
// back()). A finger held still leaves them from anywhere (the top says "Hold to close" and a ring fills round the
// bezel); a minute without a touch and the screen dimming leave too. The top is the setting's icon alone (the
// list's: the gear); its name sits straight along the bottom. The drum uses 96 px digits for levels, the same over
// every home screen, whatever the assistant or the mode: black over all of it. The first time ever, a ghost finger
// shows the list's roll and its tap once. The object is over everything and takes every touch while it shows.
// With one setting alone there is no list: its page is what opens, and going back leaves it. The assistant chooser
// (ui.h show_assistants) is the Assistant page that way (open_one), under its own title; the one switched to, or the
// one in use tapped, closes it.
#include <algorithm>
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif
#include <cmath>
#include <cstdio>
#include <string>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

enum class Kind { Level, List, Toggle, Action, Info };  // Info: lines to read, nothing to choose

struct Def {
    ui::Setting id;
    const char* title;   // its name: in the list, and straight along the bottom of its page
    Icon ic;
    Kind kind;
    uint32_t color;
    int lo, hi, step;      // a level's range, and its steps at the multiples of step (speed in hundredths)
    const char* button;    // an action's button
};

// The settings there can be, in the list's order (the app says which there are: SettingsView::pages). One colour for
// every page's buttons: violet; red only for Restart, which can't be undone.
const Def DEFS[] = {
    {ui::Setting::Volume, "Volume", Icon::Speaker, Kind::Level, VIOLET, ui::LEVEL_MIN, 100, 10, nullptr},
    {ui::Setting::Brightness, "Brightness", Icon::Sun, Kind::Level, VIOLET, ui::LEVEL_MIN, 100, 10, nullptr},
    {ui::Setting::TextSize, "Text size", Icon::TextSize, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Speed, "Speech speed", Icon::Speed, Kind::Level, VIOLET, 70, 150, 10, nullptr},
    {ui::Setting::Assistant, "Assistant", Icon::Bot, Kind::List, VIOLET, 0, 0, 0, nullptr},
    // The known networks in range, the joined one chosen, its signal as the page's icon; the last of the list is Add
    // with phone: a new one needs a password, so it is added from there (the setup QR).
    {ui::Setting::Wifi, "Wi-Fi", Icon::Wifi, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Sleep, "Light sleep", Icon::SleepTimer, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Words, "Show words", Icon::Words, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Interrupt, "Interrupt by voice", Icon::Mic, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Sounds, "Sounds", Icon::Note, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    // An extension's own on/off settings (their names and glyphs supplied in SettingsView::toggles).
    {ui::Setting::Toggle1, "", Icon::Spark, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Toggle2, "", Icon::Spark, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Toggle3, "", Icon::Spark, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Voice, "Voice", Icon::Voice, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::SetupPage, "Setup page", Icon::Qr, Kind::Action, VIOLET, 0, 0, 0, "Show QR"},
    // Optional extension action page (labels supplied in SettingsView::extra_*).
    {ui::Setting::Extra, "", Icon::Lock, Kind::Action, VIOLET, 0, 0, 0, ""},
    {ui::Setting::Tutorial, "Tutorial", Icon::Replay, Kind::Action, VIOLET, 0, 0, 0, "Show me"},
    {ui::Setting::About, "About", Icon::Info, Kind::Info, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Restart, "Restart", Icon::Power, Kind::Action, RED, 0, 0, 0, "Restart"},
};
// The list itself, drawn as a page is: a drum whose choices are the settings' names (s_names).
constexpr ui::Setting NONE = static_cast<ui::Setting>(-1);
const Def LIST = {NONE, "Settings", Icon::Gear, Kind::List, VIOLET, 0, 0, 0, nullptr};

constexpr uint32_t CLOSE_MS = 60000;    // untouched this long, they close
constexpr uint32_t SLIDE_MS = 260;      // the list giving way to a page, or coming back
constexpr uint32_t ROLL_MS = 140;       // the drum settling by one value
constexpr uint32_t DEMO_MS = 4000;      // the ghost finger
constexpr int SLOP = 12;                // a press that moves less than this is a tap
constexpr int SWIPE_PX = 40;            // sideways this far, the finger lifting goes back
constexpr float ROLL_PX = 62;           // the drum: one value per this much of a vertical drag
constexpr int MAX_PAGES = sizeof(DEFS) / sizeof(DEFS[0]);
// The Assistant and Wi-Fi pages. Switching is costly (the call hung up; another screen and maybe a sign-in, or the
// link dropped for a while), so rolling their drum only shows a choice, with what a tap does under it (HINT_Y): a tap
// on it asks, and going back leaves it. A question left this long goes away (Restart's too): a No.
constexpr uint32_t ASK_MS = 8000;
constexpr uint32_t BUSY_SEND_MS = 60;    // "Activating" is on screen before the app starts switching
constexpr uint32_t BUSY_MIN_MS = 700;    // and stays long enough to read
constexpr uint32_t BUSY_MAX_MS = 15000;  // the app never said: the drum shows the one in use again
constexpr uint32_t JOIN_MAX_MS = 25000;  // the same for a network: a join takes up to 20 s (net.cpp)
constexpr uint32_t FAILED_MS = 8000;     // a join or a switch that didn't happen says so this long, or until a touch
constexpr float FAILED_Y = CY - 124;     // that line, over the drum
const char* const ADD_NETWORK = "Add with phone";  // the Wi-Fi list's last: not a network, the way to add one

// A setting's name, straight along the bottom: slides with its page and fades out as it goes.
constexpr float TITLE_Y = 388;
constexpr float TOP_Y = 60;  // the setting's icon, at the top
constexpr float HINT_Y = 342;  // "Tap to switch", under the drum's next value
constexpr float ANSWER_Y = CY + 62;  // a question's two buttons (answers_of)
// The way out from anywhere without a swipe (lab: wizard-a-hold): a finger held still. After HOLD_MS a chip at the
// top says "Hold to close" and a ring fills round the bezel for FILL_MS, then they close; moving or lifting before
// that cancels it, and that lift is no tap. A finger that has rolled the drum or swiped never becomes a hold, however
// slowly it goes.
constexpr uint32_t CHIP = 0x333338;
constexpr uint32_t HOLD_MS = 800, FILL_MS = 700;

lv_obj_t* s_obj = nullptr;
ui::SettingsView s_v;
// An extension's own on/off setting (ui::Setting::Toggle1..3): which of SettingsView::toggles; -1: not one.
int toggle_of(ui::Setting s) {
    const int i = (int)s - (int)ui::Setting::Toggle1;
    return i >= 0 && i < 3 ? i : -1;
}
// A setting's name and glyph: its own, or the extension's for the ones it supplies.
const char* title_of(const Def& d) {
    if (const int i = toggle_of(d.id); i >= 0) return s_v.toggles[i].title.c_str();
    return d.id == ui::Setting::Extra ? s_v.extra_title.c_str() : d.title;
}
Icon icon_of(const Def& d) {
    const int i = toggle_of(d.id);
    if (i < 0) return d.ic;
    switch (s_v.toggles[i].icon) {
        case ui::ToggleIcon::Note: return Icon::Note;
        case ui::ToggleIcon::Speed: return Icon::Speed;
        default: return Icon::Spark;
    }
}
const Def* s_pages[MAX_PAGES];  // the settings there are
int s_n = 0;
std::vector<std::string> s_names;  // their names: the list's choices

int s_at = 0;             // the setting chosen in the list; with its page open, that one
bool s_in = false;        // its page is open (always, when there is no list: listed())
float s_pos = 0;          // 0: the list shows .. 1: the page, as one slides over to the other
float s_slide_from = 0;   // where the current slide began
float s_slide_t = 1;      // 0..1 progress along SLIDE_MS, eased out into s_pos
float s_frac = 0;         // the drum under the finger between two values (0.4: 40% of the way to the next); settles to 0
float s_roll_from = 0;    // where the current settle began
float s_roll_t = 1;       // 0..1 progress along ROLL_MS, eased out into s_frac
uint32_t s_ticked_at = 0, s_touched_at = 0, s_demo_at = 0;
int s_drawn_wifi = -1;    // the Wi-Fi page's signal, as drawn

// Cubic ease-out: fast start, gentle stop, no overshoot.
float ease_out(float t) {
    t = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - t * t * t;
}
void snap_slide(float pos) { s_pos = s_slide_from = pos; s_slide_t = 1; }
void start_slide(bool in) { s_in = in; s_slide_from = s_pos; s_slide_t = 0; }
void snap_roll(float frac = 0) { s_frac = s_roll_from = frac; s_roll_t = 1; }
void settle_roll() { s_roll_from = s_frac; s_roll_t = 0; }

// The finger.
// Side: a sideways swipe, which goes back when it lifts. Spent: the top button went back under the finger, and the
// rest of this press is nothing.
enum class Axis { None, Side, Roll, Spent };
lv_point_t s_down{};
bool s_pressed = false;   // down on them (a finger that pressed elsewhere, as the hold that opened them, isn't)
bool s_moved = false;     // it went past SLOP: no hold
uint32_t s_down_at = 0;
Axis s_axis = Axis::None;
int s_roll_base = 0;      // the value when the roll started
int s_roll_steps = 0;     // the steps it has applied

// The choice of the page open (the Assistant's or the Wi-Fi's: asks()) while it isn't the one in use: shown, then
// asked about once tapped, then activating or joining.
int s_pick = -1;          // -1: none
int s_answer_lit = -1;  // the question's button a finger is down on, drawn pressed (-1: none)
uint32_t s_ask_at = 0;    // the page open asks No or Yes since (0: not): "Switch to ...?", "Restart the puk?"
uint32_t s_busy_at = 0;   // activating since (0: not)
bool s_busy_sent = false; // the app was given it (on_setting)
// Activating or joining ended without it: what happened, over the drum, which shows the one still in use.
std::string s_failed;
uint32_t s_failed_at = 0;
// The Wi-Fi page's list, from s_v (build_wifi): the known networks in range and ADD_NETWORK; without a network joined,
// what the Wi-Fi is doing comes first and is the one chosen (network()). s_pick_name: the network picked, by name,
// as the list changes under it (a scan's result, the link dropping while it joins).
std::vector<std::string> s_wifi;
int s_wifi_at = 0;
std::string s_pick_name;
// The Assistant page alone, as the assistant chooser (open_one), under this title.
bool s_one = false;
std::string s_one_title;

const Def& page(int i) { return s_n ? *s_pages[std::clamp(i, 0, s_n - 1)] : LIST; }
// A list to choose from: not the chooser's page alone, nor one setting alone (a guest's Wi-Fi page).
bool listed() { return !s_one && s_n > 1; }
// What is under the finger: the page open, or the list.
const Def& cur() { return s_in ? page(s_at) : LIST; }
bool held() { return s_axis != Axis::None; }
// The hold that closes them: -1 while there is none to show, then 0..1 as the ring fills.
float hold() {
    if (!s_pressed || s_moved || held() || s_busy_at) return -1;
    const uint32_t t = lv_tick_elaps(s_down_at);
    return t < HOLD_MS ? -1 : std::min(1.0f, (float)(t - HOLD_MS) / FILL_MS);
}

// ---- values -------------------------------------------------------------------------------------------------------

// A page with a drum to roll: not an action's button, nor lines to read.
bool rolls(const Def& d) { return d.kind != Kind::Action && d.kind != Kind::Info; }
// A page that asks before its choice applies, and the one in use on it.
bool asks(const Def& d) { return d.id == ui::Setting::Assistant || d.id == ui::Setting::Wifi; }
// An action that asks before it is done: it can't be undone.
bool confirms(const Def& d) { return d.id == ui::Setting::Restart; }
int in_use(const Def& d) { return d.id == ui::Setting::Wifi ? s_wifi_at : s_v.assistant; }
// The choice shown on such a page: the one picked while it is the page shown, else the one in use.
int chosen(ui::Setting s, int used) { return s_pick >= 0 && s_in && page(s_at).id == s ? s_pick : used; }
// ADD_NETWORK is the one picked.
bool adding() { return s_in && page(s_at).id == ui::Setting::Wifi && s_pick == (int)s_wifi.size() - 1; }

int get(ui::Setting s) {
    switch (s) {
        case ui::Setting::Volume: return s_v.volume;
        case ui::Setting::Brightness: return s_v.brightness;
        case ui::Setting::TextSize: return s_v.text_size;
        case ui::Setting::Speed: return s_v.speed;
        case ui::Setting::Assistant: return chosen(s, s_v.assistant);
        case ui::Setting::Wifi: return chosen(s, s_wifi_at);
        case ui::Setting::Sleep: return s_v.sleep_at;
        case ui::Setting::Voice: return s_v.voice;
        case ui::Setting::Words: return s_v.words;
        case ui::Setting::Interrupt: return s_v.interrupt;
        case ui::Setting::Sounds: return s_v.sounds;
        case ui::Setting::Toggle1:
        case ui::Setting::Toggle2:
        case ui::Setting::Toggle3: return s_v.toggles[toggle_of(s)].on;
        default: return 0;
    }
}

void put(ui::SettingsView& v, ui::Setting s, int x) {
    switch (s) {
        case ui::Setting::Volume: v.volume = x; break;
        case ui::Setting::Brightness: v.brightness = x; break;
        case ui::Setting::TextSize: v.text_size = x; break;
        case ui::Setting::Speed: v.speed = x; break;
        case ui::Setting::Assistant: v.assistant = x; break;
        case ui::Setting::Sleep: v.sleep_at = x; break;
        case ui::Setting::Voice: v.voice = x; break;
        case ui::Setting::Words: v.words = x != 0; break;
        case ui::Setting::Interrupt: v.interrupt = x != 0; break;
        case ui::Setting::Sounds: v.sounds = x != 0; break;
        case ui::Setting::Toggle1:
        case ui::Setting::Toggle2:
        case ui::Setting::Toggle3: v.toggles[toggle_of(s)].on = x != 0; break;
        default: break;
    }
}

// The value a drum shows: a setting's, or the setting chosen in the list.
int value(const Def& d) { return &d == &LIST ? s_at : get(d.id); }

const std::vector<std::string>* options(const Def& d) {
    if (&d == &LIST) return &s_names;
    static const std::vector<std::string> TEXT_SIZES = {"Smaller", "Normal", "Larger"};
    switch (d.id) {
        case ui::Setting::TextSize: return &TEXT_SIZES;
        case ui::Setting::Assistant: return &s_v.assistants;
        case ui::Setting::Wifi: return &s_wifi;
        case ui::Setting::Sleep: return &s_v.sleep;
        case ui::Setting::Voice: return &s_v.voices;
        default: return nullptr;
    }
}
int count(const Def& d) {
    if (d.kind == Kind::Toggle) return 2;
    const auto* o = options(d);
    return o ? (int)o->size() : 0;
}

// The value k steps from v that way (the next one below, as on a phone's picker); false past either end. A level's
// steps are its ends and the multiples of its step between them (volume: 20, 30 ... 100); one the setup page
// set between two goes to the step beside it.
bool shifted(const Def& d, int v, int k, int* out) {
    if (!rolls(d)) return false;
    if (d.kind != Kind::Level) {
        *out = v + k;
        return *out >= 0 && *out < count(d);
    }
    for (; k > 0; k--) {
        if (v >= d.hi) return false;
        v = std::clamp((v / d.step + 1) * d.step, d.lo, d.hi);
    }
    for (; k < 0; k++) {
        if (v <= d.lo) return false;
        v = std::clamp(((v + d.step - 1) / d.step - 1) * d.step, d.lo, d.hi);
    }
    *out = v;
    return true;
}
// The Wi-Fi list's first line without a network joined: what the Wi-Fi is doing.
std::string network() { return status::levels().wifi == ui::Wifi::Connecting ? "Connecting" : "No Wi-Fi"; }

void build_wifi() {
    s_wifi.clear();
    s_wifi_at = 0;
    if (s_v.network.empty()) s_wifi.push_back({});  // network(), as it is when drawn (shown)
    for (const std::string& n : s_v.networks) {
        if (n == s_v.network) s_wifi_at = (int)s_wifi.size();
        s_wifi.push_back(n);
    }
    s_wifi.push_back(ADD_NETWORK);
}

// A value as shown: "70%", "1.0×", a list's choice, Off or On.
std::string shown(const Def& d, int v) {
    char b[16];
    if (d.id == ui::Setting::Wifi && v == 0 && s_v.network.empty()) return network();
    if (d.kind == Kind::Level) {
        if (d.id == ui::Setting::Speed) std::snprintf(b, sizeof(b), "%d.%d\xC3\x97", v / 100, v / 10 % 10);
        else std::snprintf(b, sizeof(b), "%d%%", v);
        return b;
    }
    if (d.kind == Kind::Toggle) return v ? "On" : "Off";
    const auto* o = options(d);
    return o && v >= 0 && v < (int)o->size() ? (*o)[v] : std::string();
}

// ---- drawing ------------------------------------------------------------------------------------------------------

// The ghost finger's moments, on the list (lab: wizard-c-first): up, the drum rolling to the next setting and back by
// itself, then a tap on the one in the middle.
struct Demo {
    float up = 0, down = 0, press = 0, t = 0;
};
Demo demo() {
    Demo m;
    if (!s_demo_at) return m;
    m.t = std::min(1.0f, (float)lv_tick_elaps(s_demo_at) / DEMO_MS);
    m.up = ease(seg(m.t, 0.08f, 0.32f));
    m.down = ease(seg(m.t, 0.40f, 0.56f));
    m.press = seg(m.t, 0.70f, 0.76f) * (1 - seg(m.t, 0.84f, 0.90f));
    return m;
}

void draw_finger(Painter& p) {
    const Demo m = demo();
    if (!s_demo_at) return;
    auto fade = [&](float a, float b, float c, float d) { return (int)(255 * seg(m.t, a, b) * (1 - seg(m.t, c, d))); };
    if (m.t < 0.38f) p.finger(CX + 90, lerp(300, 300 - ROLL_PX, m.up), 1, fade(0, 0.06f, 0.32f, 0.38f));
    else if (m.t > 0.60f) p.finger(CX, CY, m.press, fade(0.60f, 0.66f, 0.90f, 0.96f));
}

// Where a drum is between two values: the one under the finger, or the list as the ghost finger rolls it (shown,
// never chosen).
float frac_of(const Def& d) {
    if (&d == &LIST && s_demo_at) {
        const Demo m = demo();
        return m.up * (1 - m.down);
    }
    return &d == &cur() ? s_frac : 0;
}

// ---- the drum (lab: wizard-a-*) ----

// A page asking (the Assistant's or the Wi-Fi's choice, Restart), activating or joining, in place of its drum or its
// button.
bool asking(const Def& d) { return (asks(d) || confirms(d)) && (s_ask_at || s_busy_at); }
float spin() { return lv_tick_elaps(s_busy_at) * 0.36f; }  // the spinner's angle: a turn a second
ui::AssistantState assistant_state(int x) {
    return x >= 0 && x < (int)s_v.assistants_state.size() ? s_v.assistants_state[x] : ui::AssistantState::Active;
}

// What a tap on the choice x shown does: the question's first words (drum_ask), the line under the drum (hint()), and
// the question's Yes. A purchase is made on the phone (the setup page's QR), so its Yes says where, not "Buy".
struct Verb {
    const char *ask, *hint, *yes;
};
Verb verb(const Def& d, int x) {
    if (confirms(d)) return {d.title, nullptr, d.button};
    if (adding()) return {"A new network", "Tap to add", "Add"};
    const bool ends = ui::in_conversation();  // the call hangs up as the puk joins or switches (app.cpp)
    if (d.id == ui::Setting::Wifi) return {ends ? "End call and join" : "Join", "Tap to join", "Join"};
    switch (assistant_state(x)) {
        case ui::AssistantState::Available: return {"Set up", "Tap to set up", "Set up"};
        case ui::AssistantState::Unavailable: return {"Buy", "Tap to buy", "On your phone"};
        default: return {ends ? "End call and switch to" : "Switch to", "Tap to switch", "Switch"};
    }
}
// The question's buttons: Cancel, and what Yes does.
Answers answers_of(const Def& d) { return {"Cancel", verb(d, s_pick).yes}; }

void drum_ask(Painter& p, const Def& d) {
    const bool wifi = d.id == ui::Setting::Wifi, action = confirms(d);
    const std::string name = action ? "the puk" : wifi ? s_pick_name : shown(d, s_pick);
    if (s_busy_at) {
        p.arc(CX, CY - 16, 40, 6, 0, 360, G3);
        p.arc(CX, CY - 16, 40, 6, spin(), spin() + 90, d.color);
        const char* doing = wifi ? "Joining " : "Activating ";
        const std::string s = doing + fit_ends(p, name, 320 - p.text_w(doing) - p.text_w("\xE2\x80\xA6")) + "\xE2\x80\xA6";
        p.text(CX, CY + 56, s.c_str(), G1);
        return;
    }
    const int lh = text_line_h(), big_h = text_line_h(&font_rsvp_38);
    const std::string q = name + "?";
    const float q_bot = ANSWER_Y - ANSWER_H / 2.0f - 14.0f;
    float q_top;
    if (p.text_w(q.c_str(), &font_rsvp_38) <= 330) {
        q_top = q_bot - big_h;
        p.text(CX, q_top + big_h / 2.0f, q.c_str(), WHITE, &font_rsvp_38);
    } else {
        const std::string wrapped = two_lines(p, q, 330);
        const float q_h = wrapped.find('\n') != std::string::npos ? 2.0f * lh : (float)lh;
        q_top = q_bot - q_h;
        p.text(CX, q_top + q_h / 2.0f, wrapped.c_str(), WHITE);
    }
    p.text(CX, q_top - 8.0f - lh / 2.0f, verb(d, s_pick).ask, G1);
    p.answers(CX, ANSWER_Y, d.color, answers_of(d), s_answer_lit);
}

// A choice too long for the drum's middle row (a network's name can be 32 letters) scrolls in it, so both ends are
// seen: still at its start a moment, along to its end at SCROLL_PX_S, still there, and back to the start. Moving
// (the drum rolling) it is cut. s_scrolls: one is drawn scrolling (tick redraws the row).
constexpr float ROW_W = 340, SCROLL_PX_S = 40;
constexpr uint32_t SCROLL_REST_MS = 1200;
bool s_scrolls = false;
uint32_t s_scroll_at = 0;
std::string s_scroll_text;
void row_scroll(Painter& p, const std::string& s, float y, uint32_t c, const lv_font_t* f, bool scroll) {
    if (!scroll) {
        p.text(CX, y, fit(p, s, ROW_W, f).c_str(), c, f);
        return;
    }
    if (s != s_scroll_text) {
        s_scroll_text = s;
        s_scroll_at = lv_tick_get();
    }
    s_scrolls = true;
    const float over = (float)p.text_w(s.c_str(), f) - ROW_W + 6;  // its last letter whole, a little inside the edge
    const uint32_t run = (uint32_t)(over * 1000 / SCROLL_PX_S);
    uint32_t t = lv_tick_elaps(s_scroll_at) % (2 * SCROLL_REST_MS + run);
    const float off = t < SCROLL_REST_MS ? 0 : t < SCROLL_REST_MS + run ? over * (t - SCROLL_REST_MS) / run : over;
    const lv_area_t old = p.clip(p.ox + CX - ROW_W / 2, y - 30, p.ox + CX + ROW_W / 2, y + 30);
    p.text(CX - ROW_W / 2 - off, y, s.c_str(), c, f, 255, -1);
    p.unclip(old);
}
void redraw_row() {
    if (!s_obj) return;
    const lv_area_t a = {(int)(CX - ROW_W / 2) - 2, CY - 30, (int)(CX + ROW_W / 2) + 2, CY + 30};
    lv_obj_invalidate_area(s_obj, &a);
}

// Under another assistant or network shown, once the drum has settled: "Tap to switch", "Tap to join".
void hint(Painter& p, const Def& d) {
    if (!asks(d) || &d != &cur() || s_pick < 0 || s_frac != 0 || s_axis == Axis::Roll) return;
    p.text(CX, HINT_Y, verb(d, s_pick).hint, LILAC);
}

// The list or a page: its icon at the top and its drum (a button, for an action).
void drum_content(Painter& p, const Def& d) {
    if (&d != &cur() || hold() < 0) {  // the top gives way to "Hold to close" while the hold shows (draw_hold)
        if (d.id == ui::Setting::Wifi) {  // its own: the signal, the fan while it connects, struck through without
            const ui::Wifi wf = status::levels().wifi;
            p.wifi(CX, TOP_Y, 28, status::fan(wf == ui::Wifi::None ? ui::Wifi::Lost : wf), G1, 255, status::fan_t());
        } else {
            icon(p, icon_of(d), CX, TOP_Y, 28, G1);
        }
    }
    if (asking(d)) return drum_ask(p, d);
    if (&d == &cur() && s_failed_at && asks(d)) {
        const std::string s = fit(p, s_failed, 300);
        p.text(CX, FAILED_Y, s.c_str(), RED);
    }
    if (d.kind == Kind::Action) {
        const char* label = d.id == ui::Setting::Extra ? s_v.extra_button.c_str() : d.button;
        // A label too long for the 38 px letters at the button's width takes text_font() (or 24 px if still wider).
        const lv_font_t* f = p.text_w(label, &font_rsvp_38) <= 220 ? &font_rsvp_38
                             : p.text_w(label, text_font()) <= 260 ? text_font()
                                                                   : &font_ui_24;
        const float w = std::max(200.0f, p.text_w(label, f) + 64.0f);
        p.rect(CX - w / 2, CY - 44, w, 88, 44, d.color);
        p.text(CX, CY, label, d.color == RED ? WHITE : BLACK, f);
        // Under the button only an extension's own line: the button says what it does.
        if (d.id == ui::Setting::Extra && !s_v.extra_subtitle.empty())
            p.text(CX, CY + 84, fit(p, s_v.extra_subtitle, 300).c_str(), G1);
        return;
    }
    if (d.kind == Kind::Info) {  // About: the build's name, its version, commit/day, and optional device line, centred
        const float lh = (float)text_line_h(), big_h = (float)text_line_h(&font_rsvp_38);
        const bool has_dev = !s_v.about[3].empty();
        const float lines_h = has_dev ? (3 * lh + 8) : (2 * lh);
        const float top = CY - (big_h + 12 + lines_h) / 2;
        p.text(CX, top + big_h / 2, fit(p, s_v.about[0], 330, &font_rsvp_38).c_str(), WHITE, &font_rsvp_38);
        p.text(CX, top + big_h + 12 + lh / 2, fit(p, s_v.about[1], 340).c_str(), WHITE);
        p.text(CX, top + big_h + 12 + lh * 1.5f, fit(p, s_v.about[2], 340).c_str(), G1);
        if (has_dev) p.text(CX, top + big_h + 20 + lh * 2.5f, fit(p, s_v.about[3], 340).c_str(), G1);
        return;
    }
    // Levels in the 96 px digits (higher above, lower below, with + / - marks), lists and on/off as a drum of words.
    const bool big = d.kind == Kind::Level;
    const float pitch = big ? 80.0f : std::max(62.0f, (float)text_line_h() + 30.0f);
    const float frac = frac_of(d), sign = big ? -1.0f : 1.0f;
    const int v = value(d);
    for (int k = -2; k <= 2; k++) {
        int x;
        if (!shifted(d, v, k, &x)) continue;
        std::string s = shown(d, x);
        // For lists the next value sits below (like a phone's picker); for levels higher sits above so up is more.
        const float dd = std::fabs(k - frac), y = CY + sign * (k - frac) * pitch;
        // Assistant states: Active = plain, Available = leading wrench (not set up yet), Unavailable = leading cart+.
        const ui::AssistantState ast = d.id == ui::Setting::Assistant ? assistant_state(x) : ui::AssistantState::Active;
        const bool has_ic = d.id == ui::Setting::Assistant && ast != ui::AssistantState::Active;
        const Icon ic = ast == ui::AssistantState::Unavailable ? Icon::CartAdd : Icon::Wrench;
        // A list's choice is cut to the room inside the round edge: a network's name can be 32 letters.
        if (dd < 0.5f) {
            const uint32_t c = ast == ui::AssistantState::Unavailable ? G1 : d.kind == Kind::Toggle && x ? MINT : WHITE;
            // A setting's name too long for the 38 px letters takes text_font() (or 24 px if still wider), whole.
            const lv_font_t* f = big ? &font_ui_96
                                 : &d == &LIST && p.text_w(s.c_str(), &font_rsvp_38) > 366
                                     ? (p.text_w(s.c_str(), text_font()) <= 350 ? text_font() : &font_ui_24)
                                     : &font_rsvp_38;
            if (has_ic) {
                constexpr float isz = 24.0f, gap = 8.0f;
                s = fit(p, s, 340 - isz - gap, f);
                const float total = isz + gap + (float)p.text_w(s.c_str(), f);
                const float left = CX - total / 2;
                icon(p, ic, left + isz / 2, y, isz, G1, BLACK, 255);
                p.text(left + isz + gap, y, s.c_str(), c, f, 255, -1);
            } else {
                if (d.kind == Kind::List && p.text_w(s.c_str(), f) > ROW_W) {
                    row_scroll(p, s, y, c, f, &d == &cur() && s_frac == 0);
                } else {
                    p.text(CX, y + (big ? 4 : 0), s.c_str(), c, f);
                }
            }
        } else if (dd < 1.6f) {
            // Neighbours dim more as text grows so the 38 px bold choice in the middle always dominates.
            const int o = (int)lerp(text_size() >= 2 ? 175.0f : 205.0f, 50.0f, (dd - 0.5f) / 1.1f);
            if (has_ic) {
                constexpr float isz = 16.0f, gap = 8.0f;
                s = fit(p, s, 340 - isz - gap);
                const float total = isz + gap + (float)p.text_w(s.c_str());
                const float left = CX - total / 2;
                icon(p, ic, left + isz / 2, y, isz, G2, BLACK, o);
                p.text(left + isz + gap, y, s.c_str(), G2, text_font(), o, -1);
            } else {
                if (d.kind == Kind::List) s = fit_ends(p, s, 340);  // names that differ at their end stay apart
                p.text(CX, y, s.c_str(), G2, text_font(), o);
            }
        }
    }
    if (big) {
        const bool can_up = v < d.hi, can_dn = v > d.lo;
        constexpr float r = 7.0f, w = 2.5f, py = 110.0f, my = 345.0f;
        const uint32_t uc = can_up ? G2 : G4, dc = can_dn ? G2 : G4;
        const int uo = can_up ? 210 : 120, dop = can_dn ? 210 : 120;
        p.line(CX - r, py, CX + r, py, w, uc, uo);
        p.line(CX, py - r, CX, py + r, w, uc, uo);
        p.line(CX - r, my, CX + r, my, w, dc, dop);
    } else {
        p.rect(CX - 70, CY - 33, 140, 2, 1, G3);
        p.rect(CX - 70, CY + 31, 140, 2, 1, G3);
    }
    hint(p, d);
}

// A setting's name along the bottom (the list's: Settings), off screens from the middle.
void drum_title(Painter& p, const Def& d, float off) {
    const float o = 1 - std::fabs(off);
    const char* t = &d != &LIST && s_one ? s_one_title.c_str() : title_of(d);  // the chooser's; the extension's
    if (o > 0) {
        const std::string lbl = fit(p, t, 2.0f * chord(TITLE_Y + text_line_h() / 2.0f, 16));
        p.text(CX + off * W, TITLE_Y, lbl.c_str(), G1, text_font(), (int)(255 * o));
    }
}

// A finger held still: "Hold to close" in the icon's place and the ring filling round the bezel. None while the
// Assistant page is activating: nothing to do but wait.
void draw_hold(Painter& p) {
    const float h = hold();
    if (h < 0) return;
    const char* s = "Hold to close";
    const float y = TOP_Y, ch = (float)std::max(36, text_line_h() + 10);
    const float w = p.text_w(s) + 58, x0 = CX - w / 2;
    p.rect(x0, y - ch / 2, w, ch, ch / 2, CHIP);
    p.cross(x0 + 22, y, 11, 3, G1);
    p.text(x0 + 38, y, s, WHITE, text_font(), 255, -1);
    p.hold_ring(h);
}

void draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(2);
#endif
    Painter p{lv_event_get_layer(e)};
    p.fill(BLACK);
    s_scrolls = false;
    if (!s_n) return;
    // The list goes off to the left as the page comes in from the right, and back.
    if (s_pos < 1) {
        p.ox = -s_pos * W;
        drum_content(p, LIST);
        p.ox = 0;
        drum_title(p, LIST, -s_pos);
    }
    if (s_pos > 0) {
        p.ox = (1 - s_pos) * W;
        drum_content(p, page(s_at));
        p.ox = 0;
        drum_title(p, page(s_at), 1 - s_pos);
    }
    if (!s_busy_at) p.chevron(24, CY, 30, Dir::Left, 5, G1);  // back, as a sideways swipe (go_back())
    draw_hold(p);
    draw_finger(p);
    if (!s_demo_at) tutorial::over_settings(p);  // after their own ghost finger
}

void cover_cb(lv_event_t* e) {
    if (wizard::shown()) ui::set_covered(e);  // the drum's black over all of it
}

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}
// The value changed alone: what shows it, not the screen.
void redraw_value() {
    if (!s_obj) return;
    const lv_area_t a = {50, 82, W - 51, 370};
    lv_obj_invalidate_area(s_obj, &a);
}
// The page's icon alone (the Wi-Fi page's is the signal).
void redraw_icon() {
    if (!s_obj) return;
    const lv_area_t a = {CX - 22, (int)TOP_Y - 20, CX + 22, (int)TOP_Y + 20};
    lv_obj_invalidate_area(s_obj, &a);
}

// ---- touch --------------------------------------------------------------------------------------------------------

// The drum's value as shown (the list's: the setting chosen), and as the app has it: applied and saved (on_setting).
void show_value(const Def& d, int v) {
    if (&d == &LIST) {
        s_at = v;
    } else if (asks(d)) {  // only shown: asked about once tapped (tap)
        s_pick = v == in_use(d) ? -1 : v;
        s_pick_name = s_pick >= 0 && d.id == ui::Setting::Wifi ? s_wifi[s_pick] : std::string();
    } else {
        put(s_v, d.id, v);
    }
    if (d.id == ui::Setting::TextSize) redraw();
    else redraw_value();
}
void apply(const Def& d) {
    if (&d == &LIST || asks(d)) return;  // nothing to apply; after the question (answer)
    if (ui::callbacks().on_setting) ui::callbacks().on_setting(d.id, get(d.id));
}

void ask() {
    s_ask_at = lv_tick_get();
    snap_roll();
    redraw();
}
// Yes: activating or joining, until the app has switched (tick); Add with phone: the setup page's QR, at once;
// Available / Unavailable assistant: straight to the app so it can open the setup QR without spinning; Restart: the
// app's, at once. No: the drum shows the one in use again, Restart its button.
void answer(bool yes) {
    s_ask_at = 0;
    const Def& d = page(s_at);
    if (confirms(d)) {
        if (yes && ui::callbacks().on_action) ui::callbacks().on_action(ui::Action::Restart);
    } else if (yes && adding()) {
        s_pick = -1;
        if (ui::callbacks().on_action) ui::callbacks().on_action(ui::Action::Setup);
    } else if (yes && d.id == ui::Setting::Assistant && assistant_state(s_pick) != ui::AssistantState::Active) {
        const int pick = s_pick;
        s_pick = -1;
        if (ui::callbacks().on_setting) ui::callbacks().on_setting(ui::Setting::Assistant, pick);
    } else if (yes) {
        s_busy_at = lv_tick_get();
        s_busy_sent = false;
    } else {
        s_pick = -1;
    }
    redraw();
}
void forget_pick() {
    s_pick = -1;
    s_ask_at = s_busy_at = 0;
}

// Under a rolling finger: volume, brightness and text size follow it, unsaved (applied when it lifts).
void follow(const Def& d, int v) {
    const ui::Callbacks& cb = ui::callbacks();
    if (d.id == ui::Setting::Volume && cb.on_volume) cb.on_volume(v);
    if (d.id == ui::Setting::Brightness && cb.on_brightness) cb.on_brightness(v);
    if (d.id == ui::Setting::TextSize) ui::set_text_size(v);
}

// The finger that rolled the drum has gone (lifted, or the settings closed under it): its value applies.
void end_roll() {
    if (s_axis != Axis::Roll) return;
    s_axis = Axis::None;
    settle_roll();
    if (value(cur()) != s_roll_base) apply(cur());
    redraw_value();  // what a tap does, under a choice the drum stopped on (hint)
}

// One step that way, the drum rolling into it.
void step(int dir) {
    const Def& d = cur();
    int v;
    if (!shifted(d, value(d), dir, &v)) return;
    show_value(d, v);
    apply(d);
    s_frac = -(float)dir;
    settle_roll();
}

// The setting chosen in the list, tapped: its page.
void enter() {
    start_slide(true);
    snap_roll();
    redraw();
}

// A sideways swipe (or a tap on the chevron, or the top button): back to the list, and from the list, or a page that
// has none, out of the settings. Another assistant or network only shown is left, the one in use still in use; past
// a question, the answer is No.
void go_back() {
    if (s_ask_at) answer(false);
    forget_pick();
    s_failed_at = 0;
    if (!s_in || !listed()) {
        wizard::close();
        return;
    }
    start_slide(false);
    snap_roll();
    redraw();
}

void act(const Def& d) {
    const ui::Callbacks& cb = ui::callbacks();
    switch (d.id) {
        case ui::Setting::SetupPage:
            if (cb.on_action) cb.on_action(ui::Action::Setup);
            break;
        case ui::Setting::Extra:
            if (cb.on_action) cb.on_action(ui::Action::Extra);
            break;
        case ui::Setting::Tutorial:  // the lessons again (the app says on whom)
            if (cb.on_action) cb.on_action(ui::Action::Tutorial);
            else wizard::close();
            break;
        case ui::Setting::Restart:  // asked first, so a stray tap doesn't (answer)
            ask();
            break;
        default: break;
    }
}

void tap(lv_point_t pt) {
    const Def& d = cur();
    const bool middle = pt.y >= H / 3 && pt.y <= 2 * H / 3;
    if (s_ask_at) {  // No or Yes, on their buttons only; the chevron is a No and goes back
        if (const int a = answer_at(CX, ANSWER_Y, pt, answers_of(d)); a >= 0) answer(a == 1);
        else if (middle && pt.x < 80) go_back();
        return;
    }
    if (!s_in && s_pos != 0) return;  // the page it came back from is still on its way out
    if (middle && pt.x < 80) return go_back();  // the chevron
    if (d.kind == Kind::Action) {
        if (middle) act(d);
        return;
    }
    if (d.kind == Kind::Info) return;  // nothing to choose
    const int up = d.kind == Kind::Level ? 1 : -1;
    if (pt.y < H / 3) step(up);
    else if (pt.y > 2 * H / 3) step(-up);
    else if (&d == &LIST) enter();  // the setting in the middle: its page
    else if (d.kind == Kind::Toggle) step(value(d) ? -1 : 1);  // the switch itself
    else if (asks(d) && s_pick >= 0) ask();  // the choice shown, tapped: the question
    else if (d.id == ui::Setting::Assistant && assistant_state(in_use(d)) != ui::AssistantState::Active) {
        s_pick = in_use(d);
        ask();
    } else if (s_one) {  // the chooser: the one in use, tapped, is picked too
        const int v = in_use(d);
        wizard::close();
        if (ui::callbacks().on_assistant) ui::callbacks().on_assistant(v);
    }
}

void touch_cb(lv_event_t* e) {
    if (!wizard::shown()) return;
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt{};
    lv_indev_get_point(lv_indev_active(), &pt);
    s_touched_at = lv_tick_get();
    // A question's button shows pressed from the touch until the finger lifts, leaves it or moves as far as a tap may
    // (the answer is the lift's, a tap's).
    int lit = -1;
    if (s_ask_at && !s_busy_at && s_n && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) {
        const int on = answer_at(CX, ANSWER_Y, pt, answers_of(cur()));
        const bool still = std::abs(pt.x - s_down.x) < SLOP && std::abs(pt.y - s_down.y) < SLOP;  // a tap's, so far
        if (code == LV_EVENT_PRESSED || (on == s_answer_lit && still)) lit = on;
    }
    if (lit != s_answer_lit) {
        s_answer_lit = lit;
        const lv_area_t row = {0, (int)(ANSWER_Y - ANSWER_H), W - 1, (int)(ANSWER_Y + ANSWER_H)};
        if (s_obj) lv_obj_invalidate_area(s_obj, &row);
    }
    if (code == LV_EVENT_PRESSED) {
        s_down = pt;
        s_axis = Axis::None;
        s_pressed = true;
        s_moved = false;
        s_down_at = s_touched_at;
        if (s_demo_at) {  // a finger of its own stops the ghost's
            s_demo_at = 0;
            redraw();
        }
        if (s_failed_at) {  // read
            s_failed_at = 0;
            redraw_value();
        }
        return;
    }
    const int dx = pt.x - s_down.x, dy = pt.y - s_down.y;
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        // Let go after the hold showed: it is cancelled, and no tap.
        const bool still = s_pressed && !s_moved && !held() && lv_tick_elaps(s_down_at) >= HOLD_MS;
        s_pressed = false;
        if (still) {
            redraw();
            return;
        }
    } else if (code == LV_EVENT_PRESSING && !s_moved && (std::abs(dx) >= SLOP || std::abs(dy) >= SLOP)) {
        if (hold() >= 0) redraw();  // the hold showed: moving cancels it
        s_moved = true;
    }
    if (s_busy_at || !s_n) return;  // activating: nothing to do but wait
    const Def& d = cur();
    if (code == LV_EVENT_PRESSING) {
        // Sideways once it has moved at least as far sideways as up or down. A roll that hasn't stepped yet can still
        // become one: a thumb's arc, or the panel's first readings as the finger lands, often start more up or down.
        const bool side = std::abs(dx) >= SLOP && std::abs(dx) >= std::abs(dy);
        if (side && (s_axis == Axis::None || (s_axis == Axis::Roll && s_roll_steps == 0))) {
            if (s_axis == Axis::Roll && s_frac != 0) {  // the drum goes back to where it was
                snap_roll();
                redraw_value();
            }
            s_axis = Axis::Side;
        } else if (s_axis == Axis::None && s_pos == (s_in ? 1 : 0) && std::abs(dy) >= SLOP && rolls(d) &&
                   !s_ask_at) {
            s_axis = Axis::Roll;
            s_roll_base = value(d);
            s_roll_steps = 0;
        }
        if (s_axis == Axis::Roll) {
            // The drum follows the finger: pulling down brings what sits above (higher on level pages), pushing up what
            // sits below. Past either end of the range the drum stops.
            const float dir = d.kind == Kind::Level ? 1.0f : -1.0f;
            float roll = dir * (float)dy / ROLL_PX;
            int up = 0, down = 0, v;
            while (up < 64 && shifted(d, s_roll_base, up + 1, &v)) up++;
            while (down < 64 && shifted(d, s_roll_base, -(down + 1), &v)) down++;
            roll = std::clamp(roll, (float)-down, (float)up);
            const int steps = (int)std::lround(roll);
            if (steps != s_roll_steps && shifted(d, s_roll_base, steps, &v)) {
                s_roll_steps = steps;
                show_value(d, v);
                follow(d, v);
            }
            const float f = roll - steps;
            if (f != s_frac) {
                s_frac = f;
                redraw_value();
            }
        }
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    const Axis was = s_axis;
    if (was == Axis::Roll) return end_roll();  // the drum settles (tick)
    s_axis = Axis::None;
    if (was == Axis::Side) {
        if (std::abs(dx) >= SWIPE_PX) go_back();  // either way
        return;
    }
    if (was == Axis::Spent) return;
    if (code == LV_EVENT_RELEASED && std::abs(dx) < SLOP && std::abs(dy) < SLOP) tap(pt);
}

void show(bool on) {
    if (!s_obj || on == wizard::shown()) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    ui::panel_changed();
}

// The settings' names, as the list shows them.
void build_names() {
    s_names.clear();
    for (int i = 0; i < s_n; i++)
        s_names.push_back(title_of(*s_pages[i]));
}

// The settings there are, keeping the one chosen where it can. One whose page was open and is no more: the list.
void build_pages() {
    const ui::Setting cur_id = s_n ? page(s_at).id : NONE;
    s_n = 0;
    for (const Def& d : DEFS)  // the chooser: the Assistant page alone
        if (s_one && d.id == ui::Setting::Assistant) s_pages[s_n++] = &d;
    for (ui::Setting id : s_v.pages)
        for (const Def& d : DEFS)
            if (!s_one && d.id == id && s_n < MAX_PAGES) s_pages[s_n++] = &d;
    build_names();
    int at = -1;
    for (int i = 0; i < s_n; i++)
        if (s_pages[i]->id == cur_id) at = i;
    if (at < 0) {
        start_slide(false);
        snap_roll();
        forget_pick();  // and what it was asking
    }
    s_at = std::clamp(at < 0 ? s_at : at, 0, std::max(0, s_n - 1));
    if (!listed()) {  // no list: the page alone
        s_in = true;
        snap_slide(1);
    }
}

}  // namespace

namespace wizard {

void init(lv_obj_t* screen) {
    s_obj = lv_obj_create(screen);
    lv_obj_remove_style_all(s_obj);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);  // over everything: nothing under it gets a touch
    lv_obj_set_size(s_obj, W, H);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_obj, cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(s_obj, touch_cb, c, nullptr);
    build_wifi();
    build_pages();
}

void tick() {
    const uint32_t now = lv_tick_get(), dt = s_ticked_at ? lv_tick_diff(now, s_ticked_at) : 0;
    s_ticked_at = now;
    if (!shown()) return;
    if (ui::notice_visible()) s_touched_at = now;  // the setup QR over them: they wait under it
    if (const float h = hold(); h >= 0) {  // a finger held still: the ring fills, then they close
        if (h >= 1) {
            close();
            return;
        }
        redraw();
    }
    if (!held() && lv_tick_elaps(s_touched_at) >= CLOSE_MS) {
        close();
        return;
    }
    if (s_demo_at) {
        if (lv_tick_elaps(s_demo_at) >= DEMO_MS) s_demo_at = 0;
        redraw();
    }
    if (const float to = s_in ? 1.0f : 0.0f; s_pos != to) {
        const float span = std::max(0.01f, std::fabs(to - s_slide_from));
        s_slide_t = std::min(1.0f, s_slide_t + (float)dt / (SLIDE_MS * span));
        s_pos = s_slide_t >= 1.0f ? to : lerp(s_slide_from, to, ease_out(s_slide_t));
        redraw();
    }
    if (!held() && s_frac != 0) {
        const float span = std::max(0.01f, std::fabs(s_roll_from));
        s_roll_t = std::min(1.0f, s_roll_t + (float)dt / (ROLL_MS * span));
        s_frac = s_roll_t >= 1.0f ? 0.0f : s_roll_from * (1.0f - ease_out(s_roll_t));
        redraw_value();
    }
    // An unanswered question goes (a No). The Assistant and Wi-Fi pages: activating (or joining) waits for the app to
    // say the new one is in use (set), drawn a moment first so it shows before the switch takes the time. A network
    // goes to the app as its place in SettingsView::networks, and is known by its name: the list may have changed
    // since it was picked.
    if (s_ask_at && lv_tick_elaps(s_ask_at) >= ASK_MS) answer(false);
    if (s_busy_at) {
        const bool wifi = page(s_at).id == ui::Setting::Wifi;
        const uint32_t t = lv_tick_elaps(s_busy_at);
        if (!s_busy_sent && t >= BUSY_SEND_MS) {
            s_busy_sent = true;
            const auto at = std::find(s_v.networks.begin(), s_v.networks.end(), s_pick_name);
            const int v = wifi ? (at == s_v.networks.end() ? -1 : (int)(at - s_v.networks.begin())) : s_pick;
            if (ui::callbacks().on_setting) ui::callbacks().on_setting(page(s_at).id, v);
        }
        const bool there = wifi ? s_v.network == s_pick_name : s_v.assistant == s_pick;
        const bool gone = wifi && std::find(s_v.networks.begin(), s_v.networks.end(), s_pick_name) == s_v.networks.end();
        if ((s_busy_sent && (there || gone) && t >= BUSY_MIN_MS) || t >= (wifi ? JOIN_MAX_MS : BUSY_MAX_MS)) {
            if (!there) {  // out of range while it joined, or nothing came of it in the time it takes
                s_failed = !wifi ? "Couldn't switch to " + shown(page(s_at), s_pick)
                           : gone ? s_pick_name + " went out of range"
                                  : "Couldn't join " + s_pick_name;
                s_failed_at = lv_tick_get();
            }
            forget_pick();
            if (s_one && there) {  // the chooser has done its work: home, with the new assistant
                close();
                return;
            }
            redraw();
        } else {
            redraw_value();  // the spinner turns
        }
    }
    if (s_scrolls) redraw_row();
    if (s_failed_at && lv_tick_elaps(s_failed_at) >= FAILED_MS) {
        s_failed_at = 0;
        redraw_value();
    }
    // The Wi-Fi page's signal (and the fan, connecting).
    if (s_in && page(s_at).id == ui::Setting::Wifi) {
        const ui::Wifi w = status::levels().wifi;
        const int key = (int)w * 8 + std::max(0, status::fan_step());
        if (key != s_drawn_wifi) {
            s_drawn_wifi = key;
            redraw_icon();
            redraw_value();  // the network's name, or what the Wi-Fi is doing without one
        }
    }
}

void set(const ui::SettingsView& v) {
    ui::SettingsView next = v;
    const ui::Setting at = s_in ? page(s_at).id : NONE;  // the page open
    // Not under a finger (the Assistant and Wi-Fi pages' choice is kept apart: s_pick).
    if (s_axis == Axis::Roll && at != NONE && !asks(page(s_at))) put(next, at, get(at));
    // Switched to it elsewhere (the setup page).
    if (at == ui::Setting::Assistant && s_pick == next.assistant && !s_busy_at && !s_ask_at) forget_pick();
    if (next == s_v) return;
    const bool pages = next.pages != s_v.pages;
    const bool add = at == ui::Setting::Wifi && adding();
    s_v = next;
    build_wifi();
    if (at == ui::Setting::Wifi && s_pick >= 0) {  // the network picked, where it is in the list now
        const auto it = std::find(s_wifi.begin(), s_wifi.end() - 1, s_pick_name);
        const int now = it == s_wifi.end() - 1 ? -1 : (int)(it - s_wifi.begin());
        if (add) s_pick = (int)s_wifi.size() - 1;
        else if (s_busy_at) s_pick = std::max(now, 0);  // joining: known by its name until tick ends it
        else if (now >= 0 && now != s_wifi_at) s_pick = now;
        else forget_pick();  // out of range now, or joined elsewhere
    }
    if (pages) build_pages();
    else build_names();
    if (shown()) redraw();
}

void open(bool first) {
    if (s_one) {
        s_one = false;
        build_pages();
    }
    s_at = 0;
    s_in = !listed();
    snap_slide(s_in ? 1.0f : 0.0f);
    snap_roll();
    s_axis = Axis::None;
    s_pressed = false;
    forget_pick();
    s_failed_at = 0;
    s_touched_at = lv_tick_get();
    s_demo_at = first && listed() ? s_touched_at : 0;
    show(true);
    redraw();
}

bool close() {
    if (!shown()) return false;
    end_roll();
    s_axis = Axis::None;
    s_pressed = false;  // the finger still down stays theirs (LVGL's press lock) until it lifts: it opens nothing
    s_demo_at = 0;
    forget_pick();  // a question left unanswered: nothing switches
    show(false);
    if (s_one) {  // the settings' own again, for the next time they open
        s_one = false;
        build_pages();
    }
    return true;
}

bool back() {
    if (!shown()) return false;
    end_roll();
    s_axis = s_pressed ? Axis::Spent : Axis::None;  // a finger still down does nothing more
    s_demo_at = 0;
    if (s_busy_at) forget_pick();  // what was asked of the app goes on, without the page waiting for it
    go_back();
    return true;
}

void open_one(const std::string& title) {
    open(false);
    s_one = true;
    s_one_title = title;
    build_pages();
    redraw();
}

bool close_one() {
    if (!s_one || s_busy_at) return false;  // activating: it closes itself once the app has switched (tick)
    return close();
}

bool shown() { return s_obj && !lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN); }
bool asking() { return shown() && s_ask_at; }
std::string failed() { return shown() && s_failed_at ? s_failed : std::string(); }
int pressed() { return shown() ? s_answer_lit : -1; }
void refresh() { redraw(); }
void refresh_area(int x0, int y0, int x1, int y1) {
    if (!s_obj) return;
    const lv_area_t a = {x0, y0, x1, y1};
    lv_obj_invalidate_area(s_obj, &a);
}
bool covers() { return shown(); }

}  // namespace wizard

namespace ui {

void set_settings(const SettingsView& v) { wizard::set(v); }
void show_settings(bool first) {
    close_panel();
    wizard::open(first);
}
bool close_settings() { return wizard::close(); }
bool settings_shown() { return wizard::shown(); }

void show_assistants(const std::string& title, const std::vector<std::string>& names,
                     const std::vector<AssistantState>& states, int current) {
    close_panel();
    SettingsView v = s_v;
    v.assistants = names;
    v.assistants_state = states;
    v.assistant = current;
    wizard::set(v);
    wizard::open_one(title);
}
void hide_assistants() { wizard::close_one(); }

}  // namespace ui