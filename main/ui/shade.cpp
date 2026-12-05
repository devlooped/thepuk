// The quick panel: what a swipe down from the top of a home screen opens (ui.cpp starts the pull and hands the finger
// over), or a tap there (open()). A bezel dial round the home screen's middle: the middle shrinks where it stands (a
// bot's face, the Jarvis HUD's core, a provider's disc: they read disc()), volume is the left half of the bezel and
// brightness the right, the battery is between their upper ends with the network under it, and five buttons stand
// round the middle, where an X stands once it has shrunk: the way out. The home screen under the dial, its middle
// too, fades out as the dial's own comes, so no avatar shows round the X. Over the bot pages and round a provider's disc (ui.h CustomScene::disc_r) it is drawn in the
// puck's colours; in Jarvis mode the HUD is the dial: its tick band stays, its segments come back as the two levels
// with a marker across the band where each stands, and the status is in its lettering. The buttons are the same on
// every home screen. A provider's screen that doesn't say where its disc is gets a sheet instead, unrolled from the
// top edge (status row, four tiles, Settings, a handle). A swipe up closes it (a short flick will do), as does a tap
// on the middle (the dial's X), on the status (as a tap on the home screen's status opened it) or on no control of the
// sheet, 10 s untouched, or the screen dimming.
// While it is open or moving its object takes every touch: nothing reaches the home screen under it.
#include <algorithm>
#include <vector>
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

constexpr uint32_t TILE = 0x26262B, SHEET = 0x0B0B0D;
constexpr uint32_t CLOSE_MS = 10000;  // untouched this long, it closes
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
uint32_t s_touched_at = 0;
uint32_t s_ticked_at = 0;
std::string s_net;         // the network's name as the status shows it (fitted, in the look's letters)
enum class Look { Sheet, Dial, Hud };  // Hud: the dial as the Jarvis HUD draws it
Look s_net_look = Look::Sheet;
ui::Levels s_drawn_levels;  // a change of the levels repaints the status
int s_drawn_fan = -1;       // connecting: the fan's step drawn
constexpr int ROW_TOP = 30, ROW_BOTTOM = 130;  // the status's band (the sheet's row at 68, the dial's lines at 58 and 98)

// The panel's own touch.
enum class Hit { None, Mute, Sleep, Assistant, Setup, Settings, Wifi, Disc, Status, Volume, Brightness };
lv_point_t s_down{};
float s_down_open = 1;
Hit s_down_hit = Hit::None;
bool s_swiping = false;    // the press became a swipe up
Hit s_value = Hit::None;   // a finger moves a value (Volume, Brightness): its number shows in the middle's place
int s_volume = -1, s_brightness = -1;  // as shown (the app's, or the finger's while it moves them)

// A dial wherever the home screen has a middle to shrink: a bot's face, the HUD's core, a provider's disc.
Look look() {
    if (ui::scene() == ui::Scene::Jarvis) return Look::Hud;
    return ui::scene() == ui::Scene::Bots || ui::disc_scene() ? Look::Dial : Look::Sheet;
}
bool dial_look() { return look() != Look::Sheet; }
bool hud_look() { return look() == Look::Hud; }
float k() { return ease(s_open); }

// ---- the status: Wi-Fi and network, battery and percent ---------------------------------------------------------

// The status row's middle in the sheet. The dial has two lines instead: the battery near the top, between the levels'
// upper ends, and the network under it, where the screen is wider and the name has the line to itself.
constexpr float ROW_Y_SHEET = 68, BATT_Y_DIAL = 58, NET_Y_DIAL = 98;
constexpr float ROW_INSET = 18;  // its ends (the fan, the percent) stay this far inside the round edge
// In the dial, this far: clear of the arcs (212 +- 10) and their knobs (15), and of the HUD's segments (197 +- 5).
constexpr float ROW_INSET_DIAL = 47;

// The network's name, or what the Wi-Fi is doing without one; cut so that its line fits inside the round edge at its
// height: beside the fan, and in the sheet's row the battery and the percent too.
void fit_network() {
    const bool hud = hud_look();
    const ui::Wifi w = status::levels().wifi;
    std::string name = !s_q.network.empty()     ? s_q.network
                       : w == ui::Wifi::Lost       ? std::string("No Wi-Fi")
                       : w == ui::Wifi::Connecting ? std::string("Connecting")
                                                   : std::string();
    if (hud) name = ui::hud_letters(name);
    const lv_font_t* f = hud ? &font_hud_24 : &font_ui_24;
    const int space = hud ? 2 : 0;
    const char* dots = hud ? "..." : "\xE2\x80\xA6";
    auto width = [&](const std::string& s) {
        lv_point_t sz;
        lv_text_get_size(&sz, s.c_str(), f, space, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        return sz.x;
    };
    const ui::Levels& lv = status::levels();
    char num[8] = "";
    if (lv.battery >= 0) std::snprintf(num, sizeof(num), "%d%%", std::clamp(lv.battery, 0, 100));
    const float y = dial_look() ? NET_Y_DIAL : ROW_Y_SHEET;
    const float rest = 28 + 8 + (!dial_look() && lv.battery >= 0 ? 22 + 40 + 8 + width(num) : 0);  // as draw_status lays it out
    const int room = (int)(2 * chord(y - 10, dial_look() ? ROW_INSET_DIAL : ROW_INSET) - rest);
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

// The fan and the network's name centred on (CX, net_y), the battery and its percent on (CX, batt_y); at one height
// they are one row, centred together. The parts there are (no Wi-Fi of its own: no fan; no battery: no battery).
void draw_status(Painter& p, float net_y, float batt_y) {
    const ui::Levels& lv = status::levels();
    const bool hud = hud_look();
    const bool wifi = lv.wifi != ui::Wifi::None, batt = lv.battery >= 0;
    const lv_font_t* f = hud ? &font_hud_24 : &font_ui_24;
    const int space = hud ? 2 : 0;
    const uint32_t icon_c = hud ? HUD_CYAN : WHITE, text_c = hud ? WHITE : G1;
    const int pct = std::clamp(lv.battery, 0, 100);
    const bool chg = batt && lv.charging, low = status::battery_low();
    char num[8];
    std::snprintf(num, sizeof(num), hud ? "%d" : "%d%%", pct);  // the HUD's letters have no %
    const float sw = wifi && !s_net.empty() ? (float)p.text_w(s_net.c_str(), f, space) : 0;
    const float nw = batt ? (float)p.text_w(num, f, space) : 0;
    const float wpart = wifi ? 28 + (sw > 0 ? 8 + sw : 0) : 0, bpart = batt ? 40 + 8 + nw : 0;
    const bool row = net_y == batt_y;
    float x = CX - (row ? wpart + (wifi && batt ? 22 : 0) + bpart : wpart) / 2;
    if (wifi) {
        p.wifi(x + 14, net_y - 1, 28, status::fan(lv.wifi), icon_c, 255, status::fan_t());
        if (sw > 0) p.text(x + 36, net_y, s_net.c_str(), text_c, f, 255, -1, space);
        x += wpart + (batt ? 22 : 0);
    }
    if (!row) x = CX - bpart / 2;
    if (batt) {
        p.battery(x + 20, batt_y, 36, pct, chg, icon_c);
        p.text(x + 48, batt_y, num, chg ? GREEN : low ? RED : text_c, f, 255, -1, space);
    }
}

// ---- the sheet (a provider's screen without a disc) -------------------------------------------------------------

struct Tile {
    float x, y;
    Hit hit;
};
// The tiles there are, in their places: Mute, Sleep, the assistant, Setup (when enabled; an odd last tile stands
// centred in its row).
int tiles(Tile* out) {
    static const float X[] = {166, 300, 166, 300}, Y[] = {148, 148, 250, 250};
    const Hit all[] = {Hit::Mute, Hit::Sleep, Hit::Assistant, Hit::Setup};
    // Settings-locked for guests (doc/settings-lock.md): Mute, and Wi-Fi when guests can change it.
    const Hit locked[] = {Hit::Mute, Hit::Wifi};
    int n = 0;
    for (Hit h : s_q.locked ? std::vector<Hit>(locked, locked + (s_q.wifi ? 2 : 1)) : std::vector<Hit>(all, all + 4)) {
        if (h == Hit::Setup && !s_q.setup) continue;
        out[n] = {X[n], Y[n], h};
        n++;
    }
    if (n % 2) out[n - 1].x = CX;
    return n;
}

constexpr float TILE_TEXT = 114;  // a tile's label, at most, as measured (the tile is 120 wide; the ink is narrower)

// A name wider than a tile goes on two lines, broken where a word ends: at a space, or where a small letter meets a
// capital; of those, where the longer line is shortest. No such place: one line (cut by the caller).
void split_label(Painter& p, std::string& first, std::string& second) {
    second.clear();
    if (p.text_w(first.c_str()) <= TILE_TEXT) return;
    const std::string s = first;
    float best = 1e9f;
    for (size_t i = 1; i + 1 < s.size(); i++) {
        const bool at_space = s[i] == ' ';
        const bool at_cap = std::islower((unsigned char)s[i - 1]) && std::isupper((unsigned char)s[i]);
        if (!at_space && !at_cap) continue;
        const std::string a = s.substr(0, i), b = s.substr(at_space ? i + 1 : i);
        const float w = (float)std::max(p.text_w(a.c_str()), p.text_w(b.c_str()));
        if (w < best) best = w, first = a, second = b;
    }
}

constexpr float SET_X = CX - 127, SET_Y = 312, SET_W = 254, SET_H = 76;  // Settings, as wide as two tiles

void sheet(Painter& p) {
    const float edge = s_open * H, kk = k();
    // Behind it the screen dims. Open and settled, black: only the sheet's corners show it, outside the round glass,
    // and then nothing under it needs drawing (cover_cb).
    if (shade::covers()) p.fill(BLACK);
    else p.fill(BLACK, (int)(190 * kk));
    p.rect(0, edge - H, W, H, 46, SHEET);  // a round lower edge: a sheet, not a cut across the face
    const lv_area_t old = p.clip(0, 0, W, edge - 26);
    p.oy = -(1 - kk) * 20;  // its contents settle down into place as it opens
    draw_status(p, ROW_Y_SHEET, ROW_Y_SHEET);
    Tile t[4];
    const int n = tiles(t);
    for (int i = 0; i < n; i++) {
        Icon ic = Icon::Moon;
        const char* label = "Sleep";
        bool on = false;
        uint32_t on_c = VIOLET;
        switch (t[i].hit) {
            case Hit::Mute:
                on = s_q.muted;
                ic = on ? Icon::MicOff : Icon::Mic;
                label = on ? "Muted" : "Mute";
                on_c = AMBER;
                break;
            case Hit::Assistant:
                on = s_q.switchable;  // filled: a tap switches, or opens the chooser
                ic = Icon::Bot;
                label = s_q.assistant.c_str();
                break;
            case Hit::Setup:
                ic = Icon::Qr;
                label = "Setup";
                break;
            case Hit::Wifi:
                ic = Icon::Wifi;
                label = "Wi-Fi";
                break;
            default:
                break;
        }
        const float x = t[i].x, y = t[i].y;
        std::string name = label, second;  // a name too long for the tile: its second line
        split_label(p, name, second);
        if (!second.empty() || p.text_w(name.c_str()) > TILE_TEXT) {
            name = fit(p, name, TILE_TEXT);
            if (!second.empty()) second = fit(p, second, TILE_TEXT);
        }
        const bool two = !second.empty();
        const uint32_t bg = on ? on_c : TILE, fg = on ? BLACK : G1;
        p.rect(x - 60, y - 48, 120, 96, 26, bg);
        icon(p, ic, x, two ? y - 30 : y - 16, two ? 24 : 34, on ? BLACK : WHITE, bg);
        if (two) {
            p.text(x, y + 1, name.c_str(), fg);
            p.text(x, y + 28, second.c_str(), fg);
        } else {
            p.text(x, y + 26, name.c_str(), fg);
        }
    }
    if (!s_q.locked) {
        p.rect(SET_X, SET_Y, SET_W, SET_H, 38, TILE);  // as the tiles: no accent that reads as selected
        p.gear(CX - 72, 350, 19, WHITE, 255, TILE);
        p.text(CX + 22, 350, "Settings", WHITE);
    }
    p.oy = 0;
    p.unclip(old);
    // The handle on its lower edge: what you pull, and later push back up.
    if (edge > 30) p.rect(CX - 22, std::min(edge - 18, 440.0f), 44, 6, 3, G2);
}

Hit sheet_hit(lv_point_t pt) {
    Tile t[4];
    const int n = tiles(t);
    for (int i = 0; i < n; i++)
        if (std::fabs(pt.x - t[i].x) <= 60 && std::fabs(pt.y - t[i].y) <= 48) return t[i].hit;
    if (!s_q.locked && pt.x >= SET_X && pt.x <= SET_X + SET_W && pt.y >= SET_Y && pt.y <= SET_Y + SET_H)
        return Hit::Settings;
    return Hit::None;
}

// ---- the bezel dial ----------------------------------------------------------------------------------------------

// Volume 120..250 degrees (left), brightness 290..420 (right): their lower ends stop short of the speaker and the
// sun under them.
constexpr float ARC_R = 212, ARC_W = 20, VOL_A0 = 120, BRI_A1 = 420, SPAN = 130;
constexpr float BTN_R = 128, BTN_SIZE = 40, BTN_STEP = 45;  // degrees from a button to the next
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

float vol_f() { return std::clamp(s_volume, 0, 100) / 100.0f; }
float bright_f() { return std::clamp(s_brightness, 0, 100) / 100.0f; }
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
        std::snprintf(num, sizeof(num), "%d", s_value == Hit::Volume ? s_volume : s_brightness);
        if (hud) {
            p.disc(CX, CY, HUD_INSIDE, BLACK);
            p.text(CX, 200, num, WHITE, &font_hud_72);
        } else {
            p.fill(BLACK);
            p.text(CX, 196, num, WHITE, &font_ui_96);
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
        draw_status(p, NET_Y_DIAL, BATT_Y_DIAL);
        Button b[5];
        const int n = buttons(b);
        for (int i = 0; i < n; i++) {
            const float x = CX + std::cos(b[i].a * PI / 180) * BTN_R, y = CY + std::sin(b[i].a * PI / 180) * BTN_R;
            const bool on = b[i].hit == Hit::Mute && s_q.muted;
            const Icon ic = b[i].hit == Hit::Mute       ? Icon::MicOff
                            : b[i].hit == Hit::Sleep     ? Icon::Moon
                            : b[i].hit == Hit::Setup     ? Icon::Qr
                            : b[i].hit == Hit::Assistant ? Icon::Bot
                            : b[i].hit == Hit::Wifi      ? Icon::Wifi
                                                         : Icon::Gear;
            // The assistant greyed when there is no other to switch to (the sheet's tile unfilled).
            const bool idle = b[i].hit == Hit::Assistant && !s_q.switchable;
            // In the puck's own grey and white in Jarvis mode too: what a finger looks for is alike everywhere.
            const uint32_t bg = on ? AMBER : TILE;
            p.disc(x, y, BTN_SIZE, bg);
            icon(p, ic, x, y, 36, on ? BLACK : idle ? G3 : WHITE, bg);
        }
        // The middle is the way back (touch_cb): once the home screen's has shrunk to it, it says so.
        p.disc(CX, CY, EXIT_R, TILE);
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
    if (r > ARC_R - 34) {  // on the bezel: a level, if it is one
        const float a = angle_of(pt);
        if (s_volume >= 0 && a >= 100 && a <= 260) return Hit::Volume;
        if (s_brightness >= 0 && (a >= 280 || a <= 80)) return Hit::Brightness;
    }
    if (pt.y >= ROW_TOP && pt.y <= ROW_BOTTOM) return Hit::Status;  // the battery and the network, over the middle
    Button b[5];
    const int n = buttons(b);
    for (int i = 0; i < n; i++) {
        const float x = CX + std::cos(b[i].a * PI / 180) * BTN_R, y = CY + std::sin(b[i].a * PI / 180) * BTN_R;
        if ((pt.x - x) * (pt.x - x) + (pt.y - y) * (pt.y - y) <= (BTN_SIZE + 6) * (BTN_SIZE + 6)) return b[i].hit;
    }
    return Hit::None;
}

// The value under a finger on a level; past an end, that end.
int value_at(Hit arc, lv_point_t pt) {
    const float a = angle_of(pt);
    if (arc == Hit::Volume) {
        const float v = a < 90 ? 0 : a > 270 ? 1 : (a - VOL_A0) / SPAN;
        return (int)std::lround(std::clamp(v, 0.0f, 1.0f) * 100);
    }
    const float b = a < 180 ? a + 360 : a;  // 290..420
    const float v = b < 290 ? 1 : (BRI_A1 - b) / SPAN;
    return std::clamp((int)std::lround(std::clamp(v, 0.0f, 1.0f) * 100), 5, 100);  // never black (settings.cpp)
}

// ---- drawing and touch -----------------------------------------------------------------------------------------

void draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(1);
#endif
    if (s_open <= 0) return;
    if (s_net_look != look()) fit_network();
    Painter p{lv_event_get_layer(e)};
    if (dial_look()) dial(p);
    else sheet(p);
}

void cover_cb(lv_event_t* e) {
    if (shade::covers()) ui::set_covered(e);
}

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}

// A level moved under a finger: its half of the bezel and its number, not the whole screen (in Jarvis mode the HUD
// under the panel is drawn again with it, tick by tick).
void redraw_value() {
    const bool left = s_value == Hit::Volume;
    const lv_area_t side = {left ? 0 : W - 192, 0, left ? 191 : W - 1, H - 1};
    const lv_area_t number = {CX - 125, 140, CX + 125, 250};
    lv_obj_invalidate_area(s_obj, &side);
    lv_obj_invalidate_area(s_obj, &number);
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
    show(s_open > 0 || s_held);
    redraw();
}

void act(Hit h) {
    const ui::Callbacks& cb = ui::callbacks();
    if (!cb.on_action) return;
    switch (h) {
        case Hit::Mute: cb.on_action(ui::Action::Mute); break;
        case Hit::Sleep: cb.on_action(ui::Action::Sleep); break;
        case Hit::Assistant:
            if (s_q.switchable) cb.on_action(ui::Action::Assistant);
            break;
        case Hit::Setup: cb.on_action(ui::Action::Setup); break;
        case Hit::Settings: cb.on_action(ui::Action::Settings); break;
        case Hit::Wifi: cb.on_action(ui::Action::Wifi); break;
        default: break;
    }
}

void move_value(lv_point_t pt) {
    const int v = value_at(s_value, pt);
    const ui::Callbacks& cb = ui::callbacks();
    if (s_value == Hit::Volume && v != s_volume) {
        s_volume = v;
        if (cb.on_volume) cb.on_volume(v);
        redraw_value();
    } else if (s_value == Hit::Brightness && v != s_brightness) {
        s_brightness = v;
        if (cb.on_brightness) cb.on_brightness(v);
        redraw_value();
    }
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
    }
    if (s_demo || s_demo_stopped) {  // the rest of this press is nothing either
        if (s_demo) {
            s_demo = false;
            s_demo_stopped = true;
            s_held = false;
            s_to = 0;
        }
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s_down_hit = dial_look() ? dial_hit(pt) : sheet_hit(pt);
        // The center and the status can dismiss the dial as soon as it appears. Other controls wait until it settles.
        if (s_open < 1 && s_down_hit != Hit::Disc && s_down_hit != Hit::Status) s_down_hit = Hit::None;
        if (s_down_hit == Hit::Volume || s_down_hit == Hit::Brightness) {
            s_value = s_down_hit;
            move_value(pt);
            redraw();  // the number in the middle's place
        }
        return;
    }
    const int dx = pt.x - s_down.x, dy = pt.y - s_down.y;
    if (code == LV_EVENT_PRESSING) {
        if (s_value != Hit::None) {
            move_value(pt);
            return;
        }
        if (!s_swiping && dy <= -DRAG && -dy > std::abs(dx)) {
            s_swiping = true;
            s_held = true;
        }
        if (s_swiping) set_open(s_down_open + (float)dy / H);  // follows the finger up
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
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
    if (code == LV_EVENT_PRESS_LOST || std::abs(dx) >= SLOP || std::abs(dy) >= SLOP) return;
    // The middle, under the dial's X, and the status are the way back; on the sheet, so is a tap on no control (the
    // handle, the margins, under Settings, the status row).
    if (s_down_hit == Hit::Disc || s_down_hit == Hit::Status || (s_down_hit == Hit::None && !dial_look() && s_down_open >= 1)) shade::close(true);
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
    s_demo = false;
    if (!shown()) return;
    s_held = false;
    s_swiping = false;
    s_value = Hit::None;
    s_to = 0;
    if (!animate) set_open(0);
    show(s_open > 0);
}

bool shown() { return s_obj && !lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN); }
bool moving() { return shown() && (s_held || s_open != s_to || s_value != Hit::None); }
bool dial() { return dial_look(); }
bool covers() { return s_open >= 1 && !moving() && !dial_look(); }
float disc() { return dial_look() ? k() : 0; }

const ui::Quick& quick() { return s_q; }

bool demo(float open) {
    if (s_demo_stopped) {
        if (open <= 0) s_demo_stopped = false;  // the ghost is over: the next one may pull it again
        return false;
    }
    if (open <= 0) {
        if (s_demo) close(true);
        return true;
    }
    s_demo = true;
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
