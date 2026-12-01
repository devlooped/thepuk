// The settings: one setting per page, opened by the quick panel's Settings or press and hold (ui.h show_settings). A sideways swipe
// slides to the next page; a vertical one rolls the value, the drum following the finger one step per 62 px; a tap on
// the upper or lower third steps it. A value applies (on_setting, which the app sends through the setup page's own
// path, and saves) at a tap's step and when a rolling finger lifts: a drag saves once. The Assistant and Wi-Fi pages
// ask first (QUIET_MS), then show "Activating" or "Joining" until the app has switched. The volume and the brightness
// follow the finger meanwhile, as the quick panel's arcs do (on_volume, on_brightness). The way out from any page is
// the X beside the page's icon (a tap anywhere across the top) or a finger held still (the X says "Hold to close" and a
// ring fills round the bezel); the last page, Done, BOOT's short press (the app), a minute without a touch and the
// screen dimming leave too. The top is the page's icon and the X alone, as wide on every page; the page's name, as long
// as it needs, sits straight along the bottom, above the page dots. The drum uses 96 px digits for levels and a
// chevron at each edge, the same over every home screen, whatever the assistant or the mode: black over all of it.
// The first time ever, a ghost finger shows both swipes once. The object is over everything and takes every touch
// while it shows.
// The assistant chooser (ui.h show_assistants) is the Assistant page alone (open_one): the same drum and question, its
// own title along the bottom, no other pages and no dots; the one switched to, or the one in use tapped, closes it.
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

enum class Kind { Level, List, Toggle, Action };

struct Def {
    ui::Setting id;
    const char* title;   // its name, straight above the page dots
    Icon ic;
    Kind kind;
    uint32_t color;
    int lo, hi, step;      // a level's range, and its steps at the multiples of step (speed in hundredths)
    const char* button;    // an action's button
};

// One colour for every page's buttons: violet; red only for Restart, which can't be undone.
const Def DEFS[] = {
    {ui::Setting::Volume, "Volume", Icon::Speaker, Kind::Level, VIOLET, 0, 100, 10, nullptr},
    {ui::Setting::Brightness, "Brightness", Icon::Sun, Kind::Level, VIOLET, 5, 100, 10, nullptr},
    {ui::Setting::Speed, "Speech speed", Icon::Speed, Kind::Level, VIOLET, 70, 150, 10, nullptr},
    {ui::Setting::Assistant, "Assistant", Icon::Bot, Kind::List, VIOLET, 0, 0, 0, nullptr},
    // The known networks in range, the joined one chosen, its signal as the page's icon; the last of the list is Add
    // with phone: a new one needs a password, so it is added from there (the setup QR).
    {ui::Setting::Wifi, "Wi-Fi", Icon::Wifi, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Sleep, "Sleep after", Icon::Moon, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Words, "Show words", Icon::Words, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Interrupt, "Interrupt by voice", Icon::Mic, Kind::Toggle, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::Voice, "Voice", Icon::Voice, Kind::List, VIOLET, 0, 0, 0, nullptr},
    {ui::Setting::SetupPage, "Setup page", Icon::Qr, Kind::Action, VIOLET, 0, 0, 0, "Show QR"},
    // Optional extension action page (labels supplied in SettingsView::extra_*).
    {ui::Setting::Extra, "", Icon::Lock, Kind::Action, VIOLET, 0, 0, 0, ""},
    {ui::Setting::Tutorial, "Tutorial", Icon::Replay, Kind::Action, VIOLET, 0, 0, 0, "Show me"},
    {ui::Setting::Restart, "Restart", Icon::Power, Kind::Action, RED, 0, 0, 0, "Restart"},
};
// The last page, the way out: not a setting.
constexpr ui::Setting NONE = static_cast<ui::Setting>(-1);
const Def DONE = {NONE, "All set", Icon::Check, Kind::Action, VIOLET, 0, 0, 0, "Done"};

constexpr uint32_t CLOSE_MS = 60000;    // untouched this long, they close
constexpr uint32_t SLIDE_MS = 260;      // a page's width, when the finger lets go
constexpr uint32_t ROLL_MS = 140;       // the drum settling by one value
constexpr uint32_t CONFIRM_MS = 4000;   // Restart waits this long for its second tap
constexpr uint32_t DEMO_MS = 4000;      // the ghost finger
constexpr int SLOP = 12;                // a press that moves less than this is a tap
constexpr int SWIPE_PX = 40;            // sideways this far, the finger lifting turns the page (as between bots)
constexpr float ROLL_PX = 62;           // the drum: one value per this much of a vertical drag
constexpr int MAX_PAGES = 16;
// The Assistant and Wi-Fi pages. Switching is costly (the call hung up; another screen and maybe a sign-in, or the
// link dropped for a while), so rolling their drum only shows a choice: left alone this long, tapped, or when you
// turn the page, it asks; untouched, the question goes away.
constexpr uint32_t QUIET_MS = 1500;
constexpr uint32_t ASK_MS = 8000;
constexpr uint32_t BUSY_SEND_MS = 60;    // "Activating" is on screen before the app starts switching
constexpr uint32_t BUSY_MIN_MS = 700;    // and stays long enough to read
constexpr uint32_t BUSY_MAX_MS = 15000;  // the app never said: the drum shows the one in use again
constexpr uint32_t JOIN_MAX_MS = 25000;  // the same for a network: a join takes up to 20 s (net.cpp)
const char* const ADD_NETWORK = "Add with phone";  // the Wi-Fi list's last: not a network, the way to add one

constexpr float DOT_DEG = 7;  // the page dots: one every this along the bezel
// The page's name, straight above the page dots: slides with its page and fades out as it goes.
constexpr float TITLE_Y = 376;
// The way out from any page (lab: wizard-e6, wizard-a-hold). An X in a chip beside the page's icon; a tap anywhere
// above CAP_Y (the icon and the X: where no hand holding the puck rests) closes them. Or a finger held
// still: after HOLD_MS the chip says "Hold to close" and a ring fills round the bezel for FILL_MS, then they close;
// moving or lifting before that cancels it, and that lift is no tap. A finger that has rolled the drum or turned the
// page never becomes a hold, however slowly it goes.
constexpr float CAP_Y = 100;
constexpr float TOP_Y = 60, ICON_DX = 26, CHIP_R = 15;  // the icon and the chip, either side of the middle
constexpr uint32_t CHIP = 0x333338;
constexpr uint32_t HOLD_MS = 800, FILL_MS = 700;

lv_obj_t* s_obj = nullptr;
ui::SettingsView s_v;
const Def* s_pages[MAX_PAGES];
int s_n = 0;

int s_at = 0;             // the page settled on
float s_pos = 0;          // where the page row is, in pages (2.4: 40% of the way from the third to the fourth)
int s_to = 0;             // where it goes when no finger holds it
float s_frac = 0;         // the drum between two values (0.4: 40% of the way to the next); settles to 0
uint32_t s_ticked_at = 0, s_touched_at = 0, s_confirm_at = 0, s_demo_at = 0;
int s_drawn_wifi = -1;    // the Wi-Fi page's signal, as drawn

// The finger.
enum class Axis { None, Side, Roll };
lv_point_t s_down{};
bool s_pressed = false;   // down on them (a finger that pressed elsewhere, as the hold that opened them, isn't)
bool s_moved = false;     // it went past SLOP: no hold
uint32_t s_down_at = 0;
Axis s_axis = Axis::None;
int s_roll_base = 0;      // the value when the roll started
int s_roll_steps = 0;     // the steps it has applied
float s_side_from = 0;    // a sideways swipe: where the page row was at the press, as the finger moves it

// The choice of the page shown (the Assistant's or the Wi-Fi's: asks()) while it isn't the one in use: shown, then
// asked about, then activating or joining.
int s_pick = -1;          // -1: none
uint32_t s_pick_at = 0;   // when it was last changed
uint32_t s_ask_at = 0;    // asking "Switch to ...?" since (0: not)
uint32_t s_busy_at = 0;   // activating since (0: not)
bool s_busy_sent = false; // the app was given it (on_setting)
// The Wi-Fi page's list, from s_v (build_wifi): the known networks in range and ADD_NETWORK; without a network joined,
// what the Wi-Fi is doing comes first and is the one chosen (network()). s_pick_name: the network picked, by name,
// as the list changes under it (a scan's result, the link dropping while it joins).
std::vector<std::string> s_wifi;
int s_wifi_at = 0;
std::string s_pick_name;
// The Assistant page alone, as the assistant chooser (open_one), under this title.
bool s_one = false;
std::string s_one_title;

const Def& page(int i) { return *s_pages[std::clamp(i, 0, s_n - 1)]; }
bool held() { return s_axis != Axis::None; }
// The hold that closes them: -1 while there is none to show, then 0..1 as the ring fills.
float hold() {
    if (!s_pressed || s_moved || held() || s_busy_at) return -1;
    const uint32_t t = lv_tick_elaps(s_down_at);
    return t < HOLD_MS ? -1 : std::min(1.0f, (float)(t - HOLD_MS) / FILL_MS);
}
// The page's own top gives way to "Hold to close" while the hold shows.
bool top_hidden(int i) { return i == s_at && hold() >= 0; }

// ---- values -------------------------------------------------------------------------------------------------------

// A page that asks before its choice applies, and the one in use on it.
bool asks(const Def& d) { return d.id == ui::Setting::Assistant || d.id == ui::Setting::Wifi; }
int in_use(const Def& d) { return d.id == ui::Setting::Wifi ? s_wifi_at : s_v.assistant; }
// The choice shown on such a page: the one picked while it is the page shown, else the one in use.
int chosen(ui::Setting s, int used) { return s_pick >= 0 && s_n && page(s_at).id == s ? s_pick : used; }
bool adding() { return page(s_at).id == ui::Setting::Wifi && s_pick == (int)s_wifi.size() - 1; }  // ADD_NETWORK picked

int get(ui::Setting s) {
    switch (s) {
        case ui::Setting::Volume: return s_v.volume;
        case ui::Setting::Brightness: return s_v.brightness;
        case ui::Setting::Speed: return s_v.speed;
        case ui::Setting::Assistant: return chosen(s, s_v.assistant);
        case ui::Setting::Wifi: return chosen(s, s_wifi_at);
        case ui::Setting::Sleep: return s_v.sleep_at;
        case ui::Setting::Voice: return s_v.voice;
        case ui::Setting::Words: return s_v.words;
        case ui::Setting::Interrupt: return s_v.interrupt;
        default: return 0;
    }
}

void put(ui::SettingsView& v, ui::Setting s, int x) {
    switch (s) {
        case ui::Setting::Volume: v.volume = x; break;
        case ui::Setting::Brightness: v.brightness = x; break;
        case ui::Setting::Speed: v.speed = x; break;
        case ui::Setting::Assistant: v.assistant = x; break;
        case ui::Setting::Sleep: v.sleep_at = x; break;
        case ui::Setting::Voice: v.voice = x; break;
        case ui::Setting::Words: v.words = x != 0; break;
        case ui::Setting::Interrupt: v.interrupt = x != 0; break;
        default: break;
    }
}

const std::vector<std::string>* options(const Def& d) {
    switch (d.id) {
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
// steps are its ends and the multiples of its step between them (brightness: 5, 10, 20 ... 100); one the setup page
// set between two goes to the step beside it.
bool shifted(const Def& d, int v, int k, int* out) {
    if (d.kind == Kind::Action) return false;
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

// The ghost finger's moments (lab: wizard-c-first): sideways and back, then up and back.
struct Demo {
    float side = 0, back = 0, up = 0, down = 0, t = 0;
};
Demo demo() {
    Demo m;
    if (!s_demo_at) return m;
    m.t = std::min(1.0f, (float)lv_tick_elaps(s_demo_at) / DEMO_MS);
    m.side = ease(seg(m.t, 0.08f, 0.32f));
    m.back = ease(seg(m.t, 0.40f, 0.56f));
    m.up = ease(seg(m.t, 0.64f, 0.84f));
    m.down = ease(seg(m.t, 0.88f, 0.98f));
    return m;
}
constexpr float DEMO_SIDE = 200;  // px the finger travels sideways

void draw_finger(Painter& p) {
    const Demo m = demo();
    if (!s_demo_at) return;
    auto fade = [&](float a, float b, float c, float d) { return (int)(255 * seg(m.t, a, b) * (1 - seg(m.t, c, d))); };
    if (m.t < 0.38f) p.finger(lerp(330, 330 - DEMO_SIDE, m.side - m.back), 300, 1, fade(0, 0.06f, 0.32f, 0.38f));
    else if (m.t > 0.58f && page(s_at).kind != Kind::Action)
        p.finger(CX + 90, lerp(300, 300 - ROLL_PX, m.up), 1, fade(0.58f, 0.64f, 0.84f, 0.90f));
}

// The value under the finger: the page's own, or the one the ghost finger rolls to (shown, never applied).
float frac_of(int i) {
    if (i != s_at) return 0;
    const Demo m = demo();
    return s_demo_at ? m.up * (1 - m.down) : s_frac;
}

// ---- the drum (lab: wizard-a-*) ----

// The Assistant or the Wi-Fi page asking, activating or joining, in place of its drum.
bool asking(const Def& d) { return asks(d) && &d == s_pages[s_at] && (s_ask_at || s_busy_at); }
float spin() { return lv_tick_elaps(s_busy_at) * 0.36f; }  // the spinner's angle: a turn a second
ui::AssistantState assistant_state(int x) {
    return x >= 0 && x < (int)s_v.assistants_state.size() ? s_v.assistants_state[x] : ui::AssistantState::Active;
}

void drum_ask(Painter& p, const Def& d) {
    const bool wifi = d.id == ui::Setting::Wifi;
    const std::string name = wifi ? s_pick_name : shown(d, s_pick);
    if (s_busy_at) {
        p.arc(CX, CY - 16, 40, 6, 0, 360, G3);
        p.arc(CX, CY - 16, 40, 6, spin(), spin() + 90, d.color);
        const std::string s = fit(p, (wifi ? "Joining " : "Activating ") + name + "\xE2\x80\xA6", 320);
        p.text(CX, CY + 56, s.c_str(), G1);
        return;
    }
    const ui::AssistantState ast = wifi ? ui::AssistantState::Active : assistant_state(s_pick);
    const char* prompt = adding()                                 ? "A new network"
                         : wifi                                   ? "Join"
                         : ast == ui::AssistantState::Available   ? "Set up"
                         : ast == ui::AssistantState::Unavailable ? "Buy"
                                                                  : "Switch to";
    p.text(CX, CY - 72, prompt, G1);
    const std::string q = fit(p, name + "?", 330, &font_rsvp_38);
    p.text(CX, CY - 28, q.c_str(), WHITE, &font_rsvp_38);
    p.rect(CX - 124, CY + 22, 114, 72, 36, G3);
    p.text(CX - 67, CY + 58, "No", WHITE, &font_rsvp_38);
    p.rect(CX + 10, CY + 22, 114, 72, 36, d.color);
    p.text(CX + 67, CY + 58, "Yes", BLACK, &font_rsvp_38);
}

void drum_content(Painter& p, int i) {
    const Def& d = page(i);
    if (!top_hidden(i)) {  // the X beside it (draw_exit)
        if (d.id == ui::Setting::Wifi) {  // the Wi-Fi's own: its signal, the fan while it connects, struck through without
            const ui::Wifi wf = status::levels().wifi;
            p.wifi(CX - ICON_DX, TOP_Y, 28, status::fan(wf == ui::Wifi::None ? ui::Wifi::Lost : wf), G1, 255,
                   status::fan_t());
        } else {
            icon(p, d.ic, CX - ICON_DX, TOP_Y, 28, G1);
        }
    }
    if (asking(d)) return drum_ask(p, d);
    if (d.kind == Kind::Action) {
        const bool confirm = &d == s_pages[s_at] && s_confirm_at;
        const char* label = confirm ? "Restart?" : d.id == ui::Setting::Extra ? s_v.extra_button.c_str() : d.button;
        // A label too long for the 38 px letters at the button's width takes the 24 px ones.
        const lv_font_t* f = p.text_w(label, &font_rsvp_38) <= 220 ? &font_rsvp_38 : &font_ui_24;
        const float w = std::max(200.0f, p.text_w(label, f) + 64.0f);
        p.rect(CX - w / 2, CY - 44, w, 88, 44, d.color);
        p.text(CX, CY, label, d.color == RED ? WHITE : BLACK, f);
        std::string under = confirm ? "Tap again" : "Tap";
        if (d.id == ui::Setting::Extra)
            under = s_v.extra_subtitle.empty() ? std::string() : fit(p, s_v.extra_subtitle, 300);
        p.text(CX, CY + 84, under.c_str(), G1);
        return;
    }
    // Levels in the 96 px digits, lists and on/off as a drum of words.
    const bool big = d.kind == Kind::Level;
    const float pitch = big ? 80 : 62, frac = frac_of(i);
    const int v = get(d.id);
    for (int k = -2; k <= 2; k++) {
        int x;
        if (!shifted(d, v, k, &x)) continue;
        std::string s = shown(d, x);
        // The next value is below, as on a phone's picker: the drum follows the finger, so a swipe up brings it.
        const float dd = std::fabs(k - frac), y = CY + (k - frac) * pitch;
        // Assistant states: Active = plain, Available = leading gear, Unavailable = leading cart+.
        const ui::AssistantState ast = d.id == ui::Setting::Assistant ? assistant_state(x) : ui::AssistantState::Active;
        const bool has_ic = d.id == ui::Setting::Assistant && ast != ui::AssistantState::Active;
        const Icon ic = ast == ui::AssistantState::Unavailable ? Icon::CartAdd : Icon::Gear;
        // A list's choice is cut to the room between the edges' chevrons: a network's name can be 32 letters.
        if (dd < 0.5f) {
            const uint32_t c = ast == ui::AssistantState::Unavailable ? G1 : d.kind == Kind::Toggle && x ? MINT : WHITE;
            const lv_font_t* f = big ? &font_ui_96 : &font_rsvp_38;
            if (has_ic) {
                constexpr float isz = 24.0f, gap = 8.0f;
                s = fit(p, s, 340 - isz - gap, f);
                const float total = isz + gap + (float)p.text_w(s.c_str(), f);
                const float left = CX - total / 2;
                icon(p, ic, left + isz / 2, y, isz, G1, BLACK, 255);
                p.text(left + isz + gap, y, s.c_str(), c, f, 255, -1);
            } else {
                if (d.kind == Kind::List) s = fit(p, s, 340, f);
                p.text(CX, y + (big ? 4 : 0), s.c_str(), c, f);
            }
        } else if (dd < 1.6f) {
            const int o = (int)lerp(210, 60, (dd - 0.5f) / 1.1f);
            if (has_ic) {
                constexpr float isz = 16.0f, gap = 8.0f;
                s = fit(p, s, 340 - isz - gap);
                const float total = isz + gap + (float)p.text_w(s.c_str());
                const float left = CX - total / 2;
                icon(p, ic, left + isz / 2, y, isz, G1, BLACK, o);
                p.text(left + isz + gap, y, s.c_str(), G1, &font_ui_24, o, -1);
            } else {
                if (d.kind == Kind::List) s = fit(p, s, 340);
                p.text(CX, y, s.c_str(), G1, &font_ui_24, o);
            }
        }
    }
    if (!big) {
        p.rect(CX - 70, CY - 33, 140, 2, 1, G3);
        p.rect(CX - 70, CY + 31, 140, 2, 1, G3);
    }
}

// The name of page i, off pages from the one in the middle.
void drum_title(Painter& p, int i, float off) {
    const float o = 1 - std::fabs(off);
    const Def& d = page(i);
    const char* t = s_one ? s_one_title.c_str() : d.id == ui::Setting::Extra ? s_v.extra_title.c_str() : d.title;
    if (o > 0) p.text(CX + off * W, TITLE_Y, t, G1, &font_ui_24, (int)(255 * o));
}

void drum_chrome(Painter& p, float at) {
    const int i = (int)std::lround(at);
    // The pages next door: a chevron at each edge (the dots say which page this is; their icons said the title again).
    if (i > 0) p.chevron(24, CY, 30, Dir::Left, 5, G1);
    if (i < s_n - 1) p.chevron(W - 24, CY, 30, Dir::Right, 5, G1);
    // Page dots along the bottom of the bezel, a pill for the one you are on (the chooser's page alone: none).
    for (int k = 0; k < s_n && !s_one; k++) {
        const float deg = 90 + (s_n - 1) * DOT_DEG / 2 - k * DOT_DEG, a = deg * PI / 180;
        if (std::fabs(k - at) < 0.5f) p.arc(CX, CY, 210, 10, deg - 2.6f, deg + 2.6f, LILAC);
        else p.disc(CX + std::cos(a) * 210, CY + std::sin(a) * 210, 4, G3);
    }
}

// The way out (CAP_Y): the X beside the icon, and while a finger holds still, "Hold to close" in their place and the
// ring filling round the bezel. None while the Assistant page is activating: nothing to do but wait.
void draw_exit(Painter& p) {
    if (s_busy_at) return;
    const float y = TOP_Y, h = hold();
    if (h < 0) {
        p.disc(CX + ICON_DX, y, CHIP_R, CHIP);
        p.cross(CX + ICON_DX, y, 11, 3, G1);
        return;
    }
    const char* s = "Hold to close";
    const float w = p.text_w(s) + 58, x0 = CX - w / 2;
    p.rect(x0, y - 18, w, 36, 18, CHIP);
    p.cross(x0 + 22, y, 11, 3, G1);
    p.text(x0 + 38, y, s, WHITE, &font_ui_24, 255, -1);
    p.arc(CX, CY, 227, 6, 0, 360, G5);
    if (h > 0) p.arc(CX, CY, 227, 6, 270, 270 + 360 * h, LILAC);
}

void draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(2);
#endif
    if (!s_n) return;
    Painter p{lv_event_get_layer(e)};
    const Demo m = demo();
    const float pos = s_demo_at ? s_at + (m.side - m.back) * DEMO_SIDE / W : s_pos;
    p.fill(BLACK);
    // The page and the next one as the row slides.
    const int a = (int)std::floor(pos);
    for (int k = a; k <= a + 1; k++) {
        if (k < 0 || k >= s_n || (k == a + 1 && pos == a)) continue;
        p.ox = (k - pos) * W;
        drum_content(p, k);
        p.ox = 0;
        drum_title(p, k, k - pos);
    }
    drum_chrome(p, pos);
    draw_exit(p);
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
    const lv_area_t a = {60, 90, W - 61, 376};
    lv_obj_invalidate_area(s_obj, &a);
}
// The page's icon alone (the Wi-Fi page's is the signal).
void redraw_icon() {
    if (!s_obj) return;
    const lv_area_t a = {(int)(CX - ICON_DX) - 22, (int)TOP_Y - 20, (int)(CX - ICON_DX) + 22, (int)TOP_Y + 20};
    lv_obj_invalidate_area(s_obj, &a);
}

// ---- touch --------------------------------------------------------------------------------------------------------

// The page's value as shown, and as the app has it: applied and saved (on_setting).
void show_value(const Def& d, int v) {
    if (asks(d)) {  // only shown: asked about once left alone (tick)
        s_pick = v == in_use(d) ? -1 : v;
        s_pick_at = lv_tick_get();
        s_pick_name = s_pick >= 0 && d.id == ui::Setting::Wifi ? s_wifi[s_pick] : std::string();
    } else {
        put(s_v, d.id, v);
    }
    redraw_value();
}
void apply(const Def& d) {
    if (asks(d)) return;  // after the question (answer)
    if (ui::callbacks().on_setting) ui::callbacks().on_setting(d.id, get(d.id));
}

void ask() {
    s_ask_at = lv_tick_get();
    s_frac = 0;
    redraw();
}
// Yes: activating or joining, until the app has switched (tick); Add with phone: the setup page's QR, at once;
// Available / Unavailable assistant: straight to the app so it can open the setup QR without spinning. No: the drum
// shows the one in use again.
void answer(bool yes) {
    s_ask_at = 0;
    const Def& d = page(s_at);
    if (yes && adding()) {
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

// Under a rolling finger: the volume and the brightness follow it, unsaved (applied when it lifts).
void follow(const Def& d, int v) {
    const ui::Callbacks& cb = ui::callbacks();
    if (d.id == ui::Setting::Volume && cb.on_volume) cb.on_volume(v);
    if (d.id == ui::Setting::Brightness && cb.on_brightness) cb.on_brightness(v);
}

// The finger that rolled the drum has gone (lifted, or the settings closed under it): its value applies.
void end_roll() {
    if (s_axis != Axis::Roll) return;
    s_axis = Axis::None;
    if (get(page(s_at).id) != s_roll_base) apply(page(s_at));
}

// One step that way, the drum rolling into it.
void step(int dir) {
    const Def& d = page(s_at);
    int v;
    if (!shifted(d, get(d.id), dir, &v)) return;
    show_value(d, v);
    apply(d);
    s_frac = -(float)dir;
}

void turn_to(int i) {
    if (s_pick >= 0 && i != s_at) {  // leaving the Assistant or Wi-Fi page with another one shown: asked here first
        if (!s_ask_at && !s_busy_at) ask();
        i = s_at;
    }
    s_to = std::clamp(i, 0, s_n - 1);
}

// The page row has come to s_to: that is the page now.
void arrive() {
    s_at = s_to;
    s_frac = 0;
    s_confirm_at = 0;
}

// The press is a sideways swipe from here on, also one that starts while the row still slides from the last (the page
// it was going to is where this one starts: a quick second swipe isn't lost) or a roll that hasn't stepped yet.
void start_side(int dx) {
    if (s_axis == Axis::Roll) s_frac = 0;
    s_axis = Axis::Side;
    if (s_at != s_to) arrive();
    s_side_from = s_pos + (float)dx / W;
}

void act(const Def& d) {
    const ui::Callbacks& cb = ui::callbacks();
    if (&d == &DONE) {
        wizard::close();
        return;
    }
    switch (d.id) {
        case ui::Setting::SetupPage:
            if (cb.on_action) cb.on_action(ui::Action::Setup);
            break;
        case ui::Setting::Extra:
            if (cb.on_action) cb.on_action(ui::Action::Extra);
            break;
        case ui::Setting::Tutorial:  // the card, over the home screen
            wizard::close();
            tutorial::card();
            break;
        case ui::Setting::Restart:
            if (!s_confirm_at) {  // a second tap, so a stray one doesn't
                s_confirm_at = lv_tick_get();
                redraw_value();
            } else if (cb.on_action) {
                s_confirm_at = 0;
                cb.on_action(ui::Action::Restart);
            }
            break;
        default: break;
    }
}

void tap(lv_point_t pt) {
    const Def& d = page(s_at);
    if (pt.y < CAP_Y) {  // the top, where the X is: out, from any page
        wizard::close();
        return;
    }
    if (s_ask_at) {
        if (pt.y >= CY) answer(pt.x >= CX);  // the buttons: No on the left, Yes on the right
        return;
    }
    const bool middle = pt.y >= H / 3 && pt.y <= 2 * H / 3;
    if (middle && pt.x < 80) return turn_to(s_at - 1);  // the edges: the pages next door
    if (middle && pt.x > W - 80) return turn_to(s_at + 1);
    if (d.kind == Kind::Action) {
        if (middle) act(d);
        return;
    }
    if (pt.y < H / 3) step(-1);
    else if (pt.y > 2 * H / 3) step(1);
    else if (d.kind == Kind::Toggle) step(get(d.id) ? -1 : 1);  // the switch itself
    else if (asks(d) && s_pick >= 0) ask();  // the choice shown, tapped: that one (no need to wait for the question)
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
    if (s_busy_at) return;  // activating: nothing to do but wait
    const Def& d = page(s_at);
    if (code == LV_EVENT_PRESSING) {
        // Sideways once it has moved at least as far sideways as up or down. A roll that hasn't stepped yet can still
        // become one: a thumb's arc, or the panel's first readings as the finger lands, often start more up or down.
        const bool side = std::abs(dx) >= SLOP && std::abs(dx) >= std::abs(dy);
        if (side && (s_axis == Axis::None || (s_axis == Axis::Roll && s_roll_steps == 0))) {
            start_side(dx);
        } else if (s_axis == Axis::None && s_pos == s_at && std::abs(dy) >= SLOP && d.kind != Kind::Action &&
                   !s_ask_at) {
            s_axis = Axis::Roll;
            s_roll_base = get(d.id);
            s_roll_steps = 0;
        }
        if (s_axis == Axis::Side) {
            float to = s_side_from - (float)dx / W;
            if (to < 0) to /= 3;  // past either end of the row it gives a little, and comes back
            if (to > s_n - 1) to = s_n - 1 + (to - (s_n - 1)) / 3;
            s_pos = to;
            redraw();
        } else if (s_axis == Axis::Roll) {
            // Up brings the next value. Past either end of the range the drum stops.
            float roll = -(float)dy / ROLL_PX;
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
        const int to = dx <= -SWIPE_PX ? s_at + 1 : dx >= SWIPE_PX ? s_at - 1 : s_at;
        if (s_ask_at && to != s_at) answer(false);  // swiped on past the question: not that one
        turn_to(to);
        return;
    }
    if (code == LV_EVENT_RELEASED && std::abs(dx) < SLOP && std::abs(dy) < SLOP) tap(pt);
}

void show(bool on) {
    if (!s_obj || on == wizard::shown()) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    ui::panel_changed();
}

// The pages there are, keeping the one shown where it can.
void build_pages() {
    const ui::Setting cur = s_n ? s_pages[s_at]->id : NONE;
    s_n = 0;
    if (s_one) {  // the chooser: the Assistant page, no Done
        for (const Def& d : DEFS)
            if (d.id == ui::Setting::Assistant) s_pages[s_n++] = &d;
        s_at = s_to = 0;
        s_pos = 0;
        return;
    }
    for (ui::Setting id : s_v.pages)
        for (const Def& d : DEFS)
            if (d.id == id && s_n < MAX_PAGES - 1) s_pages[s_n++] = &d;
    s_pages[s_n++] = &DONE;
    int at = std::min(s_at, s_n - 1);
    for (int i = 0; i < s_n; i++)
        if (s_pages[i]->id == cur) at = i;
    if (at != s_at) s_confirm_at = 0;
    s_at = s_to = at;
    s_pos = (float)at;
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
    if (!held() && s_pos != s_to) {
        const float k = (float)dt / SLIDE_MS;
        s_pos = s_to > s_pos ? std::min((float)s_to, s_pos + k) : std::max((float)s_to, s_pos - k);
        if (s_pos == s_to && s_at != s_to) arrive();
        redraw();
    }
    if (!held() && s_frac != 0) {
        const float k = (float)dt / ROLL_MS;
        s_frac = s_frac > 0 ? std::max(0.0f, s_frac - k) : std::min(0.0f, s_frac + k);
        redraw_value();
    }
    if (s_confirm_at && lv_tick_elaps(s_confirm_at) >= CONFIRM_MS) {
        s_confirm_at = 0;
        redraw_value();
    }
    // The Assistant and Wi-Fi pages: a choice left alone is asked about; an unanswered question goes; activating (or
    // joining) waits for the app to say the new one is in use (set), drawn a moment first so it shows before the
    // switch takes the time. A network goes to the app as its place in SettingsView::networks, and is known by its
    // name: the list may have changed since it was picked.
    if (s_pick >= 0 && !s_ask_at && !s_busy_at && !held() && lv_tick_elaps(s_pick_at) >= QUIET_MS) ask();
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
    // The Wi-Fi page's signal (and the fan, connecting).
    if (page(s_at).id == ui::Setting::Wifi) {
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
    const ui::Setting at = s_n ? page(s_at).id : NONE;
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
    if (shown()) redraw();
}

void open(bool first) {
    if (s_one) {
        s_one = false;
        build_pages();
    }
    s_at = s_to = 0;
    s_pos = 0;
    s_frac = 0;
    s_confirm_at = 0;
    s_axis = Axis::None;
    s_pressed = false;
    forget_pick();
    s_touched_at = lv_tick_get();
    s_demo_at = first ? s_touched_at : 0;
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
    if (s_one) {  // the settings' own pages again, for the next time they open
        s_one = false;
        build_pages();
    }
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
void refresh() { redraw(); }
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