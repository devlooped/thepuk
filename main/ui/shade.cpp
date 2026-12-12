// The quick panel: what a swipe down from the top of a home screen opens (ui.cpp starts the pull and hands the finger
// over), or a tap on the tab (open()). A bezel dial round the home screen's middle: the middle shrinks where it stands
// (a bot's face, the Jarvis HUD's core, a provider's disc: they read disc()), volume is the left half of the bezel and
// brightness the right, the battery is between their upper ends with the network under it, and five buttons stand
// round the middle, where an X stands once it has shrunk: the way out. The home screen under the dial, its middle
// too (or the whole screen when it has no disc of its own), fades to black as the dial's own comes, so nothing shows
// round the X. Over the bot pages and custom scenes it is drawn in the puck's colours; in Jarvis mode the HUD is the
// dial: its tick band stays, its segments come back as the two levels with a marker across the band where each stands,
// and the status is in its lettering. The buttons are the same on every home screen. A swipe up closes it (a short
// flick will do), as does a tap on the middle (the dial's X), the top button, 15 s untouched, or the screen dimming.
// While it is open or moving its object takes every touch: nothing reaches the home screen under it.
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

constexpr uint32_t TILE = 0x26262B;
constexpr uint32_t CLOSE_MS = 15000;  // untouched this long, it closes
constexpr uint32_t TRAVEL_MS = 260;   // closed to open (or back) when let go
constexpr int SLOP = 20;              // a press that moves less than this is a tap
constexpr int DRAG = 12;              // up this far, the finger is closing it
// Let go this far of the way (of the screen's height), open or closed, it goes the rest by itself, else it goes back.
// A third was 155-200 px of a 466 px screen: a pull that started low, or a thumb's short one, came back.
constexpr float GO = 0.15f;
// Closing takes less: a short flick up (28 px) is enough. On the puck's glass a long swipe up from low on the panel
// was hard to make, near the round edge.
constexpr float GO_CLOSE = 0.06f;

lv_obj_t* s_obj = nullptr;
ui::Quick s_q;
float s_open = 0;          // 0 closed .. 1 open
float s_to = 0;            // where it is going by itself (when no finger holds it)
bool s_held = false;       // a finger moves it (the pull from the home screen, or a swipe up on it)
// The tutorial's ghost hand holds it (demo): no controls, and a finger of its own sends it back and stops the ghost.
bool s_demo = false, s_demo_stopped = false;
// While the ghost holds it, a finger isn't the panel's: its touches go through to the lesson under it, which stops the
// ghost (demo(0)) and takes the press as its own (a swipe down, Skip).
void set_demo(bool on) {
    s_demo = on;
    if (!s_obj) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);
}
uint32_t s_touched_at = 0;
uint32_t s_ticked_at = 0;
std::string s_net;         // the network's name as the status shows it (fitted, in the look's letters)
// A name cut to fit scrolls once the panel is open (paint::marquee_shift): the whole of it, its room, and since when.
std::string s_net_whole;
float s_net_room = 0;
uint32_t s_net_at = 0;     // the panel came fully open with this name (0: not open)
int s_net_shift = 0;       // as drawn
enum class Look { Dial, Hud };  // Hud: the dial as the Jarvis HUD draws it
Look s_net_look = Look::Dial;
ui::Levels s_drawn_levels;  // a change of the levels repaints the status
int s_drawn_fan = -1;       // connecting: the fan's step drawn
constexpr int ROW_TOP = 30, ROW_BOTTOM = 130;  // the status's band (the battery at 58, the network at 98)

// The panel's own touch.
enum class Hit { None, Mute, Sleep, Assistant, Setup, Settings, Wifi, Disc, Network, Volume, Brightness };
lv_point_t s_down{};
float s_down_open = 1;
Hit s_down_hit = Hit::None;
bool s_swiping = false;    // the press became a swipe up
Hit s_value = Hit::None;   // a finger moves a value (Volume, Brightness): its number shows in the middle's place
float s_value_from = 0;    // where along the level the finger took it, 0..1 (level_at)
int s_value_base = 0;      // and what the level stood at then
int s_volume = -1, s_brightness = -1;  // as shown (the app's, or the finger's while it moves them)

constexpr uint32_t LABELS_MS = 3000;  // Volume and Brightness along the arcs, on first open
// The button a finger is down on (or the X, Disc): drawn pressed, and a button's name takes the network's place.
Hit s_pressed_btn = Hit::None;
uint32_t s_labels_at = 0;             // first-open arc labels started (0: not showing)
bool s_labels_shown = false;          // started once this session

bool is_button(Hit h) {
    return h == Hit::Mute || h == Hit::Sleep || h == Hit::Assistant || h == Hit::Setup || h == Hit::Settings || h == Hit::Wifi;
}

const char* button_name(Hit h) {
    switch (h) {
        case Hit::Mute: return s_q.muted ? "Unmute" : "Mute";
        case Hit::Sleep: return ui::in_conversation() ? "Hang up" : "Sleep";
        case Hit::Setup: return "Setup";
        case Hit::Settings: return "Settings";
        case Hit::Assistant: return "Assistant";
        case Hit::Wifi: return "Wi-Fi";
        default: return nullptr;
    }
}

Look look() { return ui::scene() == ui::Scene::Jarvis ? Look::Hud : Look::Dial; }
bool hud_look() { return look() == Look::Hud; }
float k() { return ease(s_open); }

// ---- the status: Wi-Fi and network, battery and percent ---------------------------------------------------------

// Two lines: the battery near the top, between the levels' upper ends, and the network under it, where the screen is
// wider and the name has the line to itself.
constexpr float BATT_Y_DIAL = 58, NET_Y_DIAL = 98;
// Clear of the arcs (212 +- 10) and their knobs (15), and of the HUD's segments (197 +- 5).
constexpr float ROW_INSET_DIAL = 47;

// The network's name, or what the Wi-Fi is doing without one; cut so that its line fits inside the round edge at its
// height, beside the fan.
void fit_network() {
    const bool hud = hud_look();
    const ui::Wifi w = status::levels().wifi;
    std::string name = !s_q.network.empty()     ? s_q.network
                       : w == ui::Wifi::Lost       ? std::string("No Wi-Fi")
                       : w == ui::Wifi::Connecting ? std::string("Connecting")
                                                   : std::string();
    if (hud) name = ui::hud_letters(name);
    const lv_font_t* f = hud ? &font_hud_24 : text_font();
    const int space = hud ? 2 : 0;
    const char* dots = hud ? "..." : "\xE2\x80\xA6";
    auto width = [&](const std::string& s) {
        lv_point_t sz;
        lv_text_get_size(&sz, s.c_str(), f, space, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        return sz.x;
    };
    const float rest = 28 + 8;  // as draw_status lays it out
    const int room = (int)(2 * chord(NET_Y_DIAL - text_line_h(f) / 2.0f, ROW_INSET_DIAL) - rest);
    if (name != s_net_whole) s_net_at = s_open >= 1 ? lv_tick_get() : 0;  // a new name scrolls from its start
    s_net_whole = name;
    s_net_room = (float)room;
    if (width(name) > room) {
        const std::string whole = name;
        while (!name.empty() && width(name + dots) > room) {
            name.pop_back();
            while (!name.empty() && ((unsigned char)name.back() & 0xC0) == 0x80) name.pop_back();  // whole letters
            if (!name.empty() && (unsigned char)name.back() >= 0xC0) name.pop_back();
        }
        auto letters = [](const std::string& s, size_t from = 0) {
            int n = 0;
            for (size_t i = from; i < s.size(); i++) n += ((unsigned char)s[i] & 0xC0) != 0x80;
            return n;
        };
        // Room for fewer than 4 letters: the fan alone. Else a word cut to one or two letters goes ("PC…", not
        // "PC N…").
        const bool room4 = letters(name) >= 4;
        const size_t sp = name.rfind(' ');
        if (sp != std::string::npos && whole[name.size()] != ' ' && letters(name, sp + 1) < 3) name.erase(sp);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        name = room4 && !name.empty() ? name + dots : std::string();
    }
    s_net = name;
    s_net_look = look();
}

// The fan and the network's name centred on (CX, net_y) (or the held button's name while a finger is down on one),
// the battery and its percent on (CX, batt_y). The parts there are (no Wi-Fi of its own: no fan; no battery: no
// battery).
void draw_status(Painter& p, float net_y, float batt_y) {
    const ui::Levels& lv = status::levels();
    const bool hud = hud_look();
    const bool wifi = lv.wifi != ui::Wifi::None, batt = lv.battery >= 0;
    const lv_font_t* f = hud ? &font_hud_24 : text_font();
    const int space = hud ? 2 : 0;
    const uint32_t icon_c = hud ? HUD_CYAN : WHITE, text_c = hud ? WHITE : G1;
    const int pct = std::clamp(lv.battery, 0, 100);
    const bool chg = batt && lv.charging, low = status::battery_low();
    char num[8];
    std::snprintf(num, sizeof(num), "%d%%", pct);
    // A name cut to fit keeps its room, so the line stays where it is while the whole name slides through it.
    const bool cut = !s_net.empty() && s_net != s_net_whole;
    const float sw = !wifi || s_net.empty() ? 0 : cut ? s_net_room : (float)p.text_w(s_net.c_str(), f, space);
    const float nw = batt ? (float)p.text_w(num, f, space) : 0;
    const float wpart = wifi ? 28 + (sw > 0 ? 8 + sw : 0) : 0, bpart = batt ? 40 + 8 + nw : 0;
    if (const char* btn = button_name(s_pressed_btn)) {
        const std::string lbl = hud ? ui::hud_letters(btn) : std::string(btn);
        p.text(CX, net_y, lbl.c_str(), WHITE, f, 255, 0, space);
    } else if (wifi) {
        const float x = CX - wpart / 2;
        p.wifi(x + 14, net_y - 1, 28, status::fan(lv.wifi), icon_c, 255, status::fan_t());
        const float shift = cut && s_net_at ? marquee_shift((float)p.text_w(s_net_whole.c_str(), f, space), s_net_room,
                                                            lv_tick_elaps(s_net_at))
                                            : 0;
        s_net_shift = (int)shift;
        if (shift > 0) {  // the dial's status is on black; the HUD's has its rings behind it, and no fade
            marquee_text(p, x + 36, net_y, s_net_room, s_net_whole, shift, text_c, f, space, "...", hud ? -1 : BLACK);
        } else if (sw > 0) {
            p.text(x + 36, net_y, s_net.c_str(), text_c, f, 255, -1, space);
        }
    }
    if (batt) {
        const float x = CX - bpart / 2;
        p.battery(x + 20, batt_y, 36, pct, chg, icon_c);
        p.text(x + 48, batt_y, num, chg ? GREEN : low ? RED : text_c, f, 255, -1, space);
    }
}

// ---- the bezel dial ----------------------------------------------------------------------------------------------

// Volume 120..250 degrees (left), brightness 290..420 (right): their lower ends stop short of the speaker and the
// sun under them.
constexpr float ARC_R = 212, ARC_W = 20, VOL_A0 = 120, BRI_A1 = 420, SPAN = 130;
constexpr float BTN_R = 128, BTN_SIZE = 40, BTN_STEP = 45;  // degrees from a button to the next
constexpr float BTN_HIT = BTN_SIZE + 6;  // a button's touch circle
// A finger on the bezel moves a level: from here out, 16 px clear of the buttons' touch circles (it was 4, and a
// finger on a button's edge moved a level).
constexpr float BEZEL_R = BTN_R + BTN_HIT + 16;
// A touch on the bezel changes nothing by itself: a press on a level's knob (within KNOB_NEAR degrees of it) takes
// hold of it at once, and anywhere else on its half the finger moves VALUE_DRAG px first. Either way the level then
// moves by as much as the finger does, from where it stood. (A press used to put the level under the finger: a thumb
// round the rim took the volume from 30 to 100.)
constexpr float KNOB_NEAR = 12;
constexpr int VALUE_DRAG = 12;
constexpr float DISC_TAP = 64;  // a tap this close to the middle is on it (47 px open: ui::DISC_DIAL)
// The X in the middle, the way out: a button as the others, where the home screen's middle shrank to (dial() hides
// what is left of it).
constexpr float EXIT_R = 50, EXIT_X = 26;
// The HUD's levels: its segments, six to a level, just inside its tick band (which starts at 206), and a marker across
// both where the level stands. A finger on the bezel moves it, as it moves an arc's knob.
constexpr float SEG_R = 197, SEG_W = 10, SEG_GAP = 4, MARK_R0 = 182, MARK_R1 = 230, MARK_W = 6;
constexpr int SEG_N = 6;
constexpr float HUD_INSIDE = 204;  // inside the tick band: what a level's number clears of the HUD

struct Button {
    float a;
    Hit hit;
};
// The buttons there are, left to right in a fan under the middle, alike on both sides: five stand at 9, 6 and 3
// o'clock and half way between; four (without Setup) leave the bottom free.
int buttons(Button* out) {
    const Hit all[] = {Hit::Mute, Hit::Sleep, Hit::Setup, Hit::Settings, Hit::Assistant};
    int n = 0;
    if (s_q.locked) {  // settings-locked for guests (doc/settings-lock.md)
        out[n++].hit = Hit::Mute;
        if (s_q.wifi) out[n++].hit = Hit::Wifi;
    } else {
        for (Hit h : all)
            if (h != Hit::Setup || s_q.setup) out[n++].hit = h;
    }
    for (int i = 0; i < n; i++) out[i].a = 90 + ((n - 1) / 2.0f - i) * BTN_STEP;
    return n;
}

// A level's place along its arc, 0 at its lower end (ui::LEVEL_MIN) .. 1 at its upper (100).
float level_f(int v) { return std::clamp(v - ui::LEVEL_MIN, 0, 100 - ui::LEVEL_MIN) / float(100 - ui::LEVEL_MIN); }
float vol_f() { return level_f(s_volume); }
float bright_f() { return level_f(s_brightness); }
float vol_a() { return VOL_A0 + SPAN * vol_f(); }       // where each level stands on the bezel, degrees
float bright_a() { return BRI_A1 - SPAN * bright_f(); }

// The levels as two arcs with a knob each, growing from the bottom as the panel opens.
void arcs(Painter& p, float kk, int knob_opa) {
    const float span = SPAN * kk;
    if (s_volume >= 0) {  // the left half, from the bottom up
        p.arc(CX, CY, ARC_R, ARC_W, VOL_A0, VOL_A0 + span, TILE);
        p.arc(CX, CY, ARC_R, ARC_W, VOL_A0, VOL_A0 + span * vol_f(), VIOLET);
    }
    if (s_brightness >= 0) {  // the right half, mirrored
        p.arc(CX, CY, ARC_R, ARC_W, BRI_A1 - span, BRI_A1, TILE);
        p.arc(CX, CY, ARC_R, ARC_W, BRI_A1 - span * bright_f(), BRI_A1, AMBER);
    }
    if (knob_opa <= 0) return;
    const float av = vol_a() * PI / 180, ab = bright_a() * PI / 180;
    if (s_volume >= 0) p.disc(CX + std::cos(av) * ARC_R, CY + std::sin(av) * ARC_R, 15, WHITE, knob_opa);
    if (s_brightness >= 0) p.disc(CX + std::cos(ab) * ARC_R, CY + std::sin(ab) * ARC_R, 15, WHITE, knob_opa);
}

// The levels as the HUD draws: its segments in two fans, lit as far as each level, and a marker across the tick band.
void hud_levels(Painter& p, float kk, int mark_opa) {
    const float shown = SPAN * kk, len = (SPAN - SEG_GAP * (SEG_N - 1)) / SEG_N;
    auto fan = [&](float a0, int dir, float level, uint32_t c) {  // dir 1: clockwise from a0 (the volume)
        const float lit = SPAN * level;
        auto piece = [&](float b0, float b1, int opa) {
            if (b1 <= b0) return;
            if (dir > 0) p.arc(CX, CY, SEG_R, SEG_W, a0 + b0, a0 + b1, c, opa, false);
            else p.arc(CX, CY, SEG_R, SEG_W, a0 - b1, a0 - b0, c, opa, false);
        };
        for (int i = 0; i < SEG_N; i++) {
            const float s0 = i * (len + SEG_GAP), s1 = std::min(s0 + len, shown);
            piece(s0, std::min(s1, lit), 255);
            piece(std::max(s0, lit), s1, 80);
        }
    };
    auto mark = [&](float deg) {
        const float a = deg * PI / 180, c = std::cos(a), s = std::sin(a);
        p.line(CX + c * MARK_R0, CY + s * MARK_R0, CX + c * MARK_R1, CY + s * MARK_R1, MARK_W, WHITE, mark_opa, false);
    };
    if (s_volume >= 0) fan(VOL_A0, 1, vol_f(), HUD_CYAN);
    if (s_brightness >= 0) fan(BRI_A1, -1, bright_f(), HUD_ORANGE);
    if (mark_opa <= 0) return;
    if (s_volume >= 0) mark(vol_a());
    if (s_brightness >= 0) mark(bright_a());
}

void dial(Painter& p) {
    const bool hud = hud_look();
    const float kk = k();
    const bool readout = s_value != Hit::None;
    if (readout) {  // the number takes the middle's place, where the thumb doesn't cover it; the HUD keeps its ticks
        char num[8];
        const bool vol = s_value == Hit::Volume;
        std::snprintf(num, sizeof(num), "%d%%", vol ? s_volume : s_brightness);
        if (hud) {
            p.disc(CX, CY, HUD_INSIDE, BLACK);
            if (vol) p.speaker(CX, 148, 40, HUD_CYAN);
            else p.sun(CX, 148, 40, HUD_ORANGE);
            p.text(CX, 224, num, WHITE, &font_hud_72);
        } else {
            p.fill(BLACK);
            if (vol) p.speaker(CX, 138, 44, VIOLET);
            else p.sun(CX, 138, 44, AMBER);
            p.text(CX, 224, num, WHITE, &font_ui_96);
        }
    }
    const int o = (int)(255 * seg(kk, 0.5f, 0.9f));  // what comes once the middle has made room
    // The home screen goes as the dial's own comes: nothing of its middle is left showing round the X (an avatar's
    // parts reach past its body, a provider's line past its disc, the HUD core's halo past the core). The HUD keeps
    // its tick band.
    if (o > 0 && !readout) {
        if (hud) p.disc(CX, CY, HUD_INSIDE, BLACK, o);
        else p.fill(BLACK, o);
    }
    if (hud) hud_levels(p, kk, o);
    else arcs(p, kk, o);
    if (o <= 0) return;
    p.alpha = o / 255.0f;
    // Each level's name, under its lower end, in its colour.
    if (s_volume >= 0) p.speaker(CX - 56, 424, 32, hud ? HUD_CYAN : VIOLET);
    if (s_brightness >= 0) p.sun(CX + 56, 424, 32, hud ? HUD_ORANGE : AMBER);
    if (!readout) {
        if (s_labels_at) {
            const uint32_t el = lv_tick_elaps(s_labels_at);
            if (el < LABELS_MS) {
                const float fade = el < LABELS_MS - 500 ? 1.0f : (float)(LABELS_MS - el) / 500.0f;
                const int lo = (int)(220 * fade);
                const lv_font_t* af = hud ? &font_hud_14 : &font_ui_24;
                const float ar = hud ? 174.0f : 176.0f;
                if (s_volume >= 0) p.arc_text(ar, 185, hud ? "VOLUME" : "Volume", hud ? HUD_CYAN : LILAC, af, lo, true);
                if (s_brightness >= 0)
                    p.arc_text(ar, 355, hud ? "BRIGHTNESS" : "Brightness", hud ? HUD_ORANGE : AMBER, af, lo, true);
            }
        }
        draw_status(p, NET_Y_DIAL, BATT_Y_DIAL);
        Button b[5];
        const int n = buttons(b);
        for (int i = 0; i < n; i++) {
            const float x = CX + std::cos(b[i].a * PI / 180) * BTN_R, y = CY + std::sin(b[i].a * PI / 180) * BTN_R;
            const bool hangup = b[i].hit == Hit::Sleep && ui::in_conversation();
            const bool down = b[i].hit == s_pressed_btn;
            const float r = down ? BTN_SIZE * (1 - PRESS_SHRINK) : BTN_SIZE;
            if (hangup) {
                constexpr uint32_t HANG_RED = 0xE5484D;  // as the call pill's Hang up (ui.cpp)
                const uint32_t red = down ? pressed(HANG_RED) : HANG_RED;
                p.disc(x, y, r, red);
                p.hangup(x, y, 36, WHITE, 255, red);
                continue;
            }
            const bool on = b[i].hit == Hit::Mute && s_q.muted;
            const Icon ic = b[i].hit == Hit::Mute       ? (on ? Icon::MicOff : Icon::Mic)  // what is true now
                            : b[i].hit == Hit::Sleep     ? Icon::Moon
                            : b[i].hit == Hit::Setup     ? Icon::Qr
                            : b[i].hit == Hit::Assistant ? Icon::Bot
                            : b[i].hit == Hit::Wifi      ? Icon::Wifi
                                                         : Icon::Gear;
            // The assistant greyed when there is no other to switch to.
            const bool idle = b[i].hit == Hit::Assistant && !s_q.switchable;
            // In the puck's own grey and white in Jarvis mode too: what a finger looks for is alike everywhere.
            const uint32_t bg = down ? pressed(on ? AMBER : TILE) : on ? AMBER : TILE;
            p.disc(x, y, r, bg);
            icon(p, ic, x, y, 36, on ? BLACK : idle ? G3 : WHITE, bg);
        }
        // The middle is the way back (touch_cb): once the home screen's has shrunk to it, it says so.
        const bool down = s_pressed_btn == Hit::Disc;
        p.disc(CX, CY, down ? EXIT_R * (1 - PRESS_SHRINK) : EXIT_R, down ? pressed(TILE) : TILE);
        p.cross(CX, CY, EXIT_X, 5, WHITE);
    }
    p.rect(CX - 22, 448, 44, 6, 3, hud ? HUD_CYAN : G2);
    p.alpha = 1;
}

// Angle of a point round the middle, in degrees as LVGL's (0 = 3 o'clock, clockwise), 0..360.
float angle_of(lv_point_t pt) {
    float a = std::atan2((float)(pt.y - CY), (float)(pt.x - CX)) * 180 / PI;
    return a < 0 ? a + 360 : a;
}

Hit dial_hit(lv_point_t pt) {
    const float dx = pt.x - CX, dy = pt.y - CY, r = std::sqrt(dx * dx + dy * dy);
    if (r < DISC_TAP) return Hit::Disc;
    if (r > BEZEL_R) {  // on the bezel: a level, if it is one
        const float a = angle_of(pt);
        if (s_volume >= 0 && a >= 100 && a <= 260) return Hit::Volume;
        if (s_brightness >= 0 && (a >= 280 || a <= 80)) return Hit::Brightness;
    }
    // The network line opens Wi-Fi settings (unless locked without guest Wi-Fi); the battery line above it is inert.
    if (pt.y >= 78 && pt.y <= ROW_BOTTOM && status::levels().wifi != ui::Wifi::None && (!s_q.locked || s_q.wifi))
        return Hit::Network;
    Button b[5];
    const int n = buttons(b);
    for (int i = 0; i < n; i++) {
        const float x = CX + std::cos(b[i].a * PI / 180) * BTN_R, y = CY + std::sin(b[i].a * PI / 180) * BTN_R;
        if ((pt.x - x) * (pt.x - x) + (pt.y - y) * (pt.y - y) <= BTN_HIT * BTN_HIT) return b[i].hit;
    }
    return Hit::None;
}

// Where a finger stands along a level, 0 at its lower end .. 1 at its upper; past an end, that end.
float level_at(Hit arc, lv_point_t pt) {
    const float a = angle_of(pt);
    if (arc == Hit::Volume) return a < 90 ? 0 : a > 270 ? 1 : std::clamp((a - VOL_A0) / SPAN, 0.0f, 1.0f);
    const float b = a < 180 ? a + 360 : a;  // 290..420
    return b < 290 ? 1 : std::clamp((BRI_A1 - b) / SPAN, 0.0f, 1.0f);
}

// ---- drawing and touch -----------------------------------------------------------------------------------------

void draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(1);
#endif
    if (s_open <= 0) return;
    if (s_net_look != look()) fit_network();
    Painter p{lv_event_get_layer(e)};
    dial(p);
}

void cover_cb(lv_event_t* e) {
    if (shade::covers()) ui::set_covered(e);
}

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}

// A level moved under a finger: its half of the bezel, its icon and its number, not the whole screen (in Jarvis mode
// the HUD under the panel is drawn again with it, tick by tick).
void redraw_value() {
    const bool left = s_value == Hit::Volume;
    const lv_area_t side = {left ? 0 : W - 192, 0, left ? 191 : W - 1, H - 1};
    const lv_area_t number = {CX - 155, 110, CX + 155, 285};
    lv_obj_invalidate_area(s_obj, &side);
    lv_obj_invalidate_area(s_obj, &number);
}

// Where a button (or the X) is drawn, for a repaint of it alone.
lv_area_t btn_area(Hit h) {
    if (h == Hit::Disc) return {CX - (int)EXIT_R - 2, CY - (int)EXIT_R - 2, CX + (int)EXIT_R + 2, CY + (int)EXIT_R + 2};
    Button b[5];
    const int n = buttons(b);
    for (int i = 0; i < n; i++) {
        if (b[i].hit != h) continue;
        const int x = CX + (int)std::lround(std::cos(b[i].a * PI / 180) * BTN_R),
                  y = CY + (int)std::lround(std::sin(b[i].a * PI / 180) * BTN_R), r = (int)BTN_SIZE + 2;
        return {x - r, y - r, x + r, y + r};
    }
    return {0, 0, -1, -1};
}

void set_pressed_btn(Hit h) {
    if (h == s_pressed_btn) return;
    const Hit was = s_pressed_btn;
    s_pressed_btn = h;
    if (!s_obj) return;
    const lv_area_t row = {0, ROW_TOP, W - 1, ROW_BOTTOM};
    lv_obj_invalidate_area(s_obj, &row);
    for (Hit b : {was, h})
        if (b != Hit::None) {
            const lv_area_t a = btn_area(b);
            if (a.x2 >= a.x1) lv_obj_invalidate_area(s_obj, &a);
        }
}

void show(bool on) {
    if (!s_obj || on == !lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN)) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    ui::panel_changed();
}

void set_open(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    if (v == s_open) return;
    s_open = v;
    if (s_open < 1) s_net_at = 0;  // the name scrolls again, from its start, each time the panel is fully open
    else if (!s_net_at) s_net_at = lv_tick_get();
    if (s_open >= 1 && !s_demo && s_q.arc_labels && !s_labels_shown && (s_volume >= 0 || s_brightness >= 0)) {
        s_labels_shown = true;
        s_labels_at = lv_tick_get();
        if (ui::callbacks().on_panel_labels) ui::callbacks().on_panel_labels();
    }
    show(s_open > 0 || s_held);
    redraw();
}

void act(Hit h) {
    const ui::Callbacks& cb = ui::callbacks();
    if (!cb.on_action) return;
    switch (h) {
        case Hit::Mute: cb.on_action(ui::Action::Mute); break;
        case Hit::Sleep:
            if (ui::in_conversation()) {
                shade::close(true);
                cb.on_action(ui::Action::HangUp);
            } else {
                cb.on_action(ui::Action::Sleep);
            }
            break;
        case Hit::Assistant:
            if (s_q.switchable) cb.on_action(ui::Action::Assistant);
            break;
        case Hit::Setup: cb.on_action(ui::Action::Setup); break;
        case Hit::Settings: cb.on_action(ui::Action::Settings); break;
        case Hit::Wifi:
        case Hit::Network: cb.on_action(ui::Action::Wifi); break;
        default: break;
    }
}

// The finger takes hold of a level where it is: from here the level follows it (move_value), and its number shows.
void take_value(Hit arc, lv_point_t pt) {
    s_value = arc;
    s_value_from = level_at(arc, pt);
    s_value_base = arc == Hit::Volume ? s_volume : s_brightness;
    redraw();  // the number in the middle's place
}

// The level, moved by as much as the finger has since it took hold.
void move_value(lv_point_t pt) {
    const int to = s_value_base + (int)std::lround((level_at(s_value, pt) - s_value_from) * (100 - ui::LEVEL_MIN));
    const int v = std::clamp(to, ui::LEVEL_MIN, 100);
    const ui::Callbacks& cb = ui::callbacks();
    if (s_value == Hit::Volume) {
        if (v == s_volume) return;
        s_volume = v;
        if (cb.on_volume) cb.on_volume(v);
    } else {
        if (v == s_brightness) return;
        s_brightness = v;
        if (cb.on_brightness) cb.on_brightness(v);
    }
    redraw_value();
}

void touch_cb(lv_event_t* e) {
    if (!shade::shown()) return;  // closed under the finger (standby, the screen dimming): the rest of it is nothing
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt{};
    lv_indev_get_point(lv_indev_active(), &pt);
    s_touched_at = lv_tick_get();
    if (code == LV_EVENT_PRESSED) {  // a press that stops the ghost's demo too: the rest of it is judged from here
        s_down = pt;
        s_down_open = s_open;
        s_swiping = false;
        s_value = Hit::None;
        s_down_hit = Hit::None;
        set_pressed_btn(Hit::None);
    }
    if (s_demo || s_demo_stopped) {  // the rest of this press is nothing either
        if (s_demo) {
            set_demo(false);
            s_demo_stopped = true;
            s_held = false;
            s_to = 0;
        }
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s_down_hit = dial_hit(pt);
        // The center can dismiss the dial as soon as it appears. Other controls wait until it settles.
        if (s_open < 1 && s_down_hit != Hit::Disc) s_down_hit = Hit::None;
        if (is_button(s_down_hit) || s_down_hit == Hit::Disc) set_pressed_btn(s_down_hit);
        if (s_down_hit == Hit::Volume || s_down_hit == Hit::Brightness) {
            const float knob = s_down_hit == Hit::Volume ? vol_f() : bright_f();
            if (std::fabs(level_at(s_down_hit, pt) - knob) * SPAN <= KNOB_NEAR) take_value(s_down_hit, pt);
        }
        return;
    }
    const int dx = pt.x - s_down.x, dy = pt.y - s_down.y;
    if (code == LV_EVENT_PRESSING) {
        if (s_value != Hit::None) {
            move_value(pt);
            return;
        }
        if (s_down_hit == Hit::Volume || s_down_hit == Hit::Brightness) {  // on the bezel: never the swipe up
            if (dx * dx + dy * dy >= VALUE_DRAG * VALUE_DRAG) take_value(s_down_hit, pt);
            return;
        }
        if (!s_swiping && dy <= -DRAG && -dy > std::abs(dx)) {
            s_swiping = true;
            s_held = true;
            set_pressed_btn(Hit::None);
        }
        if (s_swiping) {
            set_open(s_down_open + (float)dy / H);  // follows the finger up
        } else if (is_button(s_down_hit)) {
            // While a finger is down on a button, show its name; sliding off clears it and cancels the tap.
            set_pressed_btn(dial_hit(pt) == s_down_hit ? s_down_hit : Hit::None);
        } else if (s_down_hit == Hit::Disc) {  // the X: pressed while it is still a tap
            set_pressed_btn(std::abs(dx) < SLOP && std::abs(dy) < SLOP ? Hit::Disc : Hit::None);
        }
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    const Hit held_btn = s_pressed_btn;
    set_pressed_btn(Hit::None);
    if (s_value != Hit::None) {
        s_value = Hit::None;
        redraw();
        if (ui::callbacks().on_save) ui::callbacks().on_save();
        return;
    }
    if (s_swiping) {
        s_swiping = false;
        s_held = false;
        s_to = s_open < 1 - GO_CLOSE ? 0 : 1;  // up past GO_CLOSE: it closes
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) return;
    if (is_button(s_down_hit)) {
        if (held_btn == s_down_hit && dial_hit(pt) == s_down_hit) act(s_down_hit);
        return;
    }
    if (std::abs(dx) >= SLOP || std::abs(dy) >= SLOP) return;
    // The middle, under the dial's X, is the way back.
    if (s_down_hit == Hit::Disc) shade::close(true);
    else act(s_down_hit);
}

}  // namespace

namespace shade {

void init(lv_obj_t* screen) {
    s_obj = lv_obj_create(screen);
    lv_obj_remove_style_all(s_obj);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);  // over the home screen: it gets no touch while this is up
    lv_obj_set_size(s_obj, W, H);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_obj, cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(s_obj, touch_cb, c, nullptr);
}

void tick() {
    const uint32_t now = lv_tick_get(), dt = s_ticked_at ? lv_tick_diff(now, s_ticked_at) : 0;
    s_ticked_at = now;
    if (!shown()) return;
    if (!s_held && s_value == Hit::None && s_open >= 1 && lv_tick_elaps(s_touched_at) >= CLOSE_MS) s_to = 0;
    if (!s_held && s_open != s_to) {
        const float step = (float)dt / TRAVEL_MS;
        set_open(s_to > s_open ? std::min(s_to, s_open + step) : std::max(s_to, s_open - step));
    }
    if (s_labels_at) {
        const uint32_t el = lv_tick_elaps(s_labels_at);
        if (el >= LABELS_MS) {
            s_labels_at = 0;
            redraw();
        } else if (el >= LABELS_MS - 500) {
            redraw();
        }
    }
    // A cut name sliding through its room: its line alone.
    if (s_net_at && s_open >= 1 && !s_net.empty() && s_net != s_net_whole) {
        const lv_font_t* f = hud_look() ? &font_hud_24 : text_font();
        const int space = hud_look() ? 2 : 0;
        if ((int)marquee_shift((float)text_w_of(s_net_whole.c_str(), f, space), s_net_room, lv_tick_elaps(s_net_at)) !=
            s_net_shift) {
            const int h = text_line_h(f);
            const lv_area_t line = {0, (int)NET_Y_DIAL - h, W - 1, (int)NET_Y_DIAL + h};
            lv_obj_invalidate_area(s_obj, &line);
        }
    }
    // The status alone: the levels changed, or the fan lights one more arc (connecting).
    const int fan_step = status::fan_step();
    if (s_open > 0 && (!(status::levels() == s_drawn_levels) || fan_step != s_drawn_fan)) {
        if (!(status::levels() == s_drawn_levels)) fit_network();
        s_drawn_levels = status::levels();
        s_drawn_fan = fan_step;
        const lv_area_t row = {0, ROW_TOP, W - 1, ROW_BOTTOM};
        lv_obj_invalidate_area(s_obj, &row);
    }
}

void follow(float open) {
    s_held = true;
    s_to = 1;
    s_touched_at = lv_tick_get();
    show(true);
    set_open(open);
}

void let_go() {
    s_held = false;
    s_touched_at = lv_tick_get();
    s_to = s_open > GO ? 1 : 0;  // past GO, it opens by itself
    if (s_open <= 0) show(false);
}

void open() {
    s_held = false;
    s_to = 1;
    s_touched_at = lv_tick_get();
    show(true);
}

void close(bool animate) {
    set_demo(false);
    if (!shown()) return;
    s_held = false;
    s_swiping = false;
    s_value = Hit::None;
    s_pressed_btn = Hit::None;
    s_labels_at = 0;
    s_to = 0;
    if (!animate) set_open(0);
    show(s_open > 0);
}

bool shown() { return s_obj && !lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN); }
bool moving() { return shown() && (s_held || s_open != s_to || s_value != Hit::None); }
const char* pressed() {
    if (!shown()) return nullptr;
    switch (s_pressed_btn) {
        case Hit::Mute: return "mute";
        case Hit::Sleep: return "sleep";
        case Hit::Assistant: return "assistant";
        case Hit::Setup: return "setup";
        case Hit::Settings: return "settings";
        case Hit::Wifi: return "wifi";
        case Hit::Disc: return "x";
        default: return nullptr;
    }
}
bool covers() { return s_open >= 1 && !hud_look(); }
float disc() { return k(); }

const ui::Quick& quick() { return s_q; }
void refresh() {
    fit_network();
    if (s_open > 0) redraw();
}

bool demo(float open) {
    if (s_demo_stopped) {
        if (open <= 0) s_demo_stopped = false;  // the ghost is over: the next one may pull it again
        return false;
    }
    if (open <= 0) {
        if (s_demo) close(true);
        return true;
    }
    if (!s_demo) set_demo(true);
    follow(open);
    return true;
}

void set(const ui::Quick& q) {
    if (q == s_q) return;
    s_q = q;
    if (s_value != Hit::Volume) s_volume = q.volume;  // not under a finger
    if (s_value != Hit::Brightness) s_brightness = q.brightness;
    fit_network();
    if (s_open > 0) redraw();
}

}  // namespace shade
