// The screen lock's keypad (ui.h show_lock; doc/screen-lock.md), also the settings lock's (doc/settings-lock.md): the
// 10 digits round the edge of the round screen, like a rotary phone's dial (1 at the top, clockwise, 0 last), and in
// the middle a padlock, the puck's levels and a dot for each digit of the PIN (4, or the settings lock's 8) that fills
// as it's typed. Both locks on: an Owner key under the padlock switches the screen lock's keypad to the settings
// PIN's 8 digits. A digit lights while it is pressed and is typed when the finger lifts on it; sliding off it gives it
// up. The last digit sends the PIN (on_pin) at once, with no OK; a wrong one (lock_wrong) shakes the dots red, clears
// them and says "Incorrect PIN" a moment. While tries are on hold the digits grey out and the middle counts down.
// Delete, a pill under the dots, takes back the last digit. Owner and Delete take a touch KEY_HIT high, but not where
// it is a digit's (HIT_IN round the middle).
//
// The object is on LVGL's top layer, over the home screens, the settings and the notices: a notice shown while it is
// up waits under it (ui.cpp keeps it on top), but for one that asks to show over it (a firmware update's). It takes
// every touch while it shows. While the screen is dim or off (ui::dimmed) a touch only wakes the puck (on_lock_touch),
// and types nothing.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

constexpr float RING_R = 180;   // the digits' centres from the screen's
constexpr float KEY_R = 42;     // a digit's disc
constexpr float HIT_IN = 118, HIT_OUT = 240;  // a press this far from the middle is on the ring
constexpr float DOT_Y = 236, DOT_DX = 38, DOT_DX_8 = 28, DOT_R = 10;
constexpr float OWN_Y = 194, OWN_W = 112, OWN_H = 44;  // the Owner key, between the padlock and the dots
constexpr float DEL_Y = 300;    // Delete, under the dots
constexpr float DEL_W = 132, DEL_H = 52;
constexpr float KEY_HIT = 80, KEY_HIT_W = 150;  // the touch of each: 80 px high (6 mm), clipped by HIT_IN
constexpr float TOP_Y = 150;    // the padlock and the levels, over the dots
constexpr uint32_t FLASH_MS = 160;  // a digit typed stays lit this long after the finger lifts
constexpr uint32_t SHAKE_MS = 420;  // a wrong PIN
constexpr uint32_t WRONG_MS = 2000;  // and "Incorrect PIN" under the dots
constexpr uint32_t SEND_MS = 120;   // the 4th dot shows before the PIN goes
constexpr uint32_t ANSWER_MS = 3000;  // the app's answer never came: the keypad takes digits again

lv_obj_t* s_obj = nullptr;
std::string s_typed;
std::string s_label = "Enter PIN";  // under the dots before the first digit (show_lock)
std::string s_shown_label = s_label;  // as now: "Settings PIN" while the Owner key is on
int s_digits = 4, s_base_digits = 4;  // the PIN's length now, and as show_lock asked
bool s_owner_key = false;     // both locks on: the Owner key shows (show_lock)
bool s_owner_down = false;
int s_key = -1;              // the digit under the finger (0..9 on the ring), lit; -1: none, or slid off
int s_flash = -1;            // the digit just typed, lit since s_flash_at
uint32_t s_flash_at = 0;
uint32_t s_shake_at = 0;     // a wrong PIN, since (0: none): the shake
uint32_t s_wrong_at = 0;     // and its words, since (0: none)
uint32_t s_wait_until = 0;   // lv_tick: tries on hold until (0: none)
uint32_t s_full_at = 0;      // the 4th digit typed at: the PIN goes SEND_MS later
uint32_t s_sent_at = 0;      // the PIN went to the app at: no digits until it answers (lock_wrong, hide_lock)
bool s_asleep = false;       // the screen is dim or off: a touch only wakes it
uint32_t s_woke_at = 0;      // and when it came back: the touch that woke it from light sleep lands just after
bool s_ignore = false;       // the rest of this press types nothing (it woke the screen)
bool s_del_down = false;
int s_shown_secs = -1;       // the countdown as drawn

// The digit at ring position i (0 at the top, clockwise): 1..9, then 0.
int digit_at(int i) { return (i + 1) % 10; }
float angle_of(int i) { return 270 + i * 36.0f; }
float key_x(int i) { return CX + RING_R * std::cos(angle_of(i) * PI / 180); }
float key_y(int i) { return CY + RING_R * std::sin(angle_of(i) * PI / 180); }

bool waiting() { return s_wait_until && lv_tick_get() - s_wait_until > 0x80000000u; }  // now before s_wait_until
int wait_secs() { return waiting() ? (int)((s_wait_until - lv_tick_get() + 999) / 1000) : 0; }

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}

void draw_cb(lv_event_t* e) {
    Painter p{lv_event_get_layer(e)};
    p.fill(BLACK);
    const uint32_t now = lv_tick_get();
    const bool hold = waiting();
    // The ring of digits.
    for (int i = 0; i < 10; i++) {
        const float x = key_x(i), y = key_y(i);
        const bool lit = s_key == i || (s_flash == i && now - s_flash_at < FLASH_MS);
        if (lit) p.disc(x, y, KEY_R, G3);
        else p.ring(x, y, KEY_R - 1, 2, hold ? G5 : G4);
        char s[2] = {(char)('0' + digit_at(i)), 0};
        p.text(x, y, s, hold ? G4 : WHITE, &font_rsvp_38);
    }
    const int lh = text_line_h();
    const bool shake = !hold && s_shake_at && now - s_shake_at < SHAKE_MS;
    const bool two_line = !hold && s_typed.empty() && !shake && s_shown_label.find('\n') != std::string::npos;
    // The padlock, and the levels beside it (lifted a little when a two-line prompt uses the space above the dots).
    const float top_y = two_line ? 124.0f : s_owner_key ? 136.0f : TOP_Y;
    const ui::Levels& lv = status::levels();
    icon(p, Icon::Lock, CX, top_y, 34, hold ? G3 : G1);
    if (lv.wifi != ui::Wifi::None) p.wifi(CX - 52, top_y + 2, 20, status::fan(lv.wifi), G2, 255, status::fan_t());
    if (lv.battery >= 0) p.battery(CX + 52, top_y + 2, 30, lv.battery, lv.charging, lv.battery_low() ? RED : G2);
    if (hold) {
        char s[32];
        const int secs = wait_secs();
        if (secs >= 60) snprintf(s, sizeof s, "%d:%02d", secs / 60, secs % 60);
        else snprintf(s, sizeof s, "0:%02d", secs);
        p.text(CX, CY - 14, "Try again in", G2, text_font());
        p.text(CX, CY + 14 + text_line_h(&font_rsvp_38) / 2.0f, s, WHITE, &font_rsvp_38);
        return;
    }
    // The dots: filled as typed; red and shaking for a wrong PIN.
    float dx = 0;
    if (shake) {
        const float t = (float)(now - s_shake_at) / SHAKE_MS;
        dx = 14 * std::sin(t * PI * 6) * (1 - t);
    }
    const float step = s_digits > 4 ? DOT_DX_8 : DOT_DX;
    for (int k = 0; k < s_digits; k++) {
        const float x = CX + (k - (s_digits - 1) / 2.0f) * step + dx;
        if (shake) p.disc(x, DOT_Y, DOT_R, RED);
        else if (k < (int)s_typed.size()) p.disc(x, DOT_Y, DOT_R, WHITE);
        else p.ring(x, DOT_Y, DOT_R - 1, 2, G2);
    }
    auto draw_wrapped = [&](const std::string& s, float cy, float max_w, float max_step, uint32_t c) {
        const std::string w = two_lines(p, s, max_w);
        const size_t br = w.find('\n');
        if (br == std::string::npos) {
            p.text(CX, cy, w.c_str(), c, text_font());
        } else {
            const float ls = std::min((float)lh, max_step);
            p.text(CX, cy - ls / 2.0f, w.substr(0, br).c_str(), c, text_font());
            p.text(CX, cy + ls / 2.0f, w.substr(br + 1).c_str(), c, text_font());
        }
    };
    if (!s_typed.empty() && !s_full_at && !s_sent_at) {
        const float dw = std::max(DEL_W, (float)p.text_w("Delete") + 40.0f);
        const float dh = std::max(DEL_H, (float)lh + 14.0f);
        p.rect(CX - dw / 2, DEL_Y - dh / 2, dw, dh, dh / 2, s_del_down ? G4 : G5);
        p.frame(CX - dw / 2, DEL_Y - dh / 2, dw, dh, dh / 2, 2, G4);
        p.text(CX, DEL_Y, "Delete", s_del_down ? WHITE : G1, text_font());
    } else if (s_wrong_at && now - s_wrong_at < WRONG_MS) {
        if (s_typed.empty()) p.text(CX, DEL_Y, "Incorrect PIN", RED, text_font());
    } else if (s_typed.empty() && !shake) {
        // Two-line prompts (e.g. a new PIN): first line in G1 above the dots, cancel hint in G2 below, each wrapped
        // inside the ring's clear width so neither reaches the 8 and 4 keys at 30 or 32 px.
        const size_t nl = s_shown_label.find('\n');
        if (nl == std::string::npos) {
            if (!s_shown_label.empty()) draw_wrapped(s_shown_label, DEL_Y, 236.0f, 36.0f, G2);
        } else {
            draw_wrapped(s_shown_label.substr(0, nl), 185.0f, 224.0f, 33.0f, G1);
            draw_wrapped(s_shown_label.substr(nl + 1), 298.0f, 224.0f, 35.0f, G2);
        }
    }
    if (s_owner_key && s_typed.empty() && !shake) {
        const bool on = s_digits != s_base_digits;
        const char* lbl = on ? "Back" : "Owner";
        const float ow = std::max(OWN_W, (float)p.text_w(lbl) + 34.0f);
        const float oh = std::max(OWN_H, (float)lh + 10.0f);
        p.rect(CX - ow / 2, OWN_Y - oh / 2, ow, oh, oh / 2, s_owner_down ? G4 : on ? G3 : G5);
        if (!on) p.frame(CX - ow / 2, OWN_Y - oh / 2, ow, oh, oh / 2, 2, G4);
        p.text(CX, OWN_Y, lbl, on ? WHITE : G1, text_font());
    }
}

void cover_cb(lv_event_t* e) {
    if (ui::lock_shown()) ui::set_covered(e);
}

// The ring position under a press, or -1.
int key_under(lv_point_t pt) {
    const float dx = pt.x - CX, dy = pt.y - CY, d = std::sqrt(dx * dx + dy * dy);
    if (d < HIT_IN || d > HIT_OUT) return -1;
    float a = std::atan2(dy, dx) * 180 / PI - 270;  // from the top, clockwise
    while (a < -18) a += 360;
    while (a >= 342) a -= 360;
    return std::clamp((int)std::lround(a / 36), 0, 9);
}

// A key of the middle (Owner, Delete) at y: KEY_HIT_W by KEY_HIT round it, inside HIT_IN (the ring's is the digits').
bool on_middle_key(lv_point_t pt, float y) {
    const float dx = pt.x - CX, dy = pt.y - CY;
    return std::fabs(dx) <= KEY_HIT_W / 2 && std::fabs(pt.y - y) <= KEY_HIT / 2 && dx * dx + dy * dy < HIT_IN * HIT_IN;
}

bool on_owner(lv_point_t pt) { return s_owner_key && s_typed.empty() && on_middle_key(pt, OWN_Y); }

bool on_delete(lv_point_t pt) { return on_middle_key(pt, DEL_Y); }

bool typing() { return (int)s_typed.size() < s_digits && !s_full_at && !s_sent_at; }

void type(char c) {
    if (!typing()) return;
    s_typed += c;
    s_shake_at = s_wrong_at = 0;
    if ((int)s_typed.size() == s_digits) s_full_at = lv_tick_get();
    redraw();
}

void touch_cb(lv_event_t* e) {
    if (!ui::lock_shown()) return;
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt{};
    lv_indev_get_point(lv_indev_active(), &pt);
    if (code == LV_EVENT_PRESSED) {
        s_ignore = s_asleep || lv_tick_elaps(s_woke_at) < 300;
        if (ui::callbacks().on_lock_touch) ui::callbacks().on_lock_touch();
        if (s_ignore || waiting()) return;
        const int k = key_under(pt);
        if (k >= 0 && typing()) {  // lit; typed as it lifts
            s_key = k;
            redraw();
        } else if (!s_typed.empty() && on_delete(pt)) {
            s_del_down = true;
            redraw();
        } else if (on_owner(pt)) {
            s_owner_down = true;
            redraw();
        }
        return;
    }
    if (code == LV_EVENT_PRESSING) {
        if (s_key >= 0 && key_under(pt) != s_key) {  // slid off: given up
            s_key = -1;
            redraw();
        }
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_key >= 0) {
            const int k = s_key;
            s_key = -1;
            if (code == LV_EVENT_RELEASED && key_under(pt) == k) {
                s_flash = k;
                s_flash_at = lv_tick_get();
                type((char)('0' + digit_at(k)));
                if (ui::callbacks().on_pin_key) ui::callbacks().on_pin_key();
            }
            redraw();
        }
        if (s_del_down) {
            s_del_down = false;
            if (code == LV_EVENT_RELEASED && on_delete(pt) && !s_typed.empty() && !s_full_at && !s_sent_at)
                s_typed.pop_back();
            redraw();
        }
        if (s_owner_down) {  // the Owner key: the settings PIN's 8 digits, or back to the screen lock's
            s_owner_down = false;
            if (code == LV_EVENT_RELEASED && on_owner(pt)) {
                const bool to_owner = s_digits == s_base_digits;
                s_digits = to_owner ? 8 : s_base_digits;
                s_shown_label = to_owner ? std::string("Settings PIN") : s_label;
            }
            redraw();
        }
        s_ignore = false;
    }
}

}  // namespace

namespace lockscreen {

void init() {
    s_obj = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_obj);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);  // nothing under it gets a touch
    lv_obj_set_size(s_obj, W, H);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_obj, cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(s_obj, touch_cb, c, nullptr);
}

void tick() {
    if (!ui::lock_shown()) return;
    const uint32_t now = lv_tick_get();
    if (s_full_at && now - s_full_at >= SEND_MS) {
        const std::string pin = s_typed;
        s_full_at = 0;
        s_sent_at = now;
        redraw();
        if (ui::callbacks().on_pin) ui::callbacks().on_pin(pin);  // may hide it, or say it was wrong
        return;
    }
    if (s_sent_at && now - s_sent_at >= ANSWER_MS) {
        s_sent_at = 0;
        s_typed.clear();
        redraw();
    }
    if (s_flash >= 0 && now - s_flash_at >= FLASH_MS) {
        s_flash = -1;
        redraw();
    }
    if (s_shake_at) {
        if (now - s_shake_at >= SHAKE_MS) s_shake_at = 0;
        redraw();
    }
    if (s_wrong_at && now - s_wrong_at >= WRONG_MS) {
        s_wrong_at = 0;
        redraw();
    }
    if (s_wait_until) {
        const int secs = wait_secs();
        if (!secs) s_wait_until = 0;
        if (secs != s_shown_secs) {
            s_shown_secs = secs;
            redraw();
        }
    }
    if (status::fan_step() >= 0) redraw();  // the Wi-Fi joining: its fan moves
}

void raise() {
    if (s_obj) lv_obj_move_foreground(s_obj);
}

void refresh() {
    if (ui::lock_shown()) redraw();
}

void asleep(bool on) {
    if (s_asleep && !on) s_woke_at = lv_tick_get();
    s_asleep = on;
}

}  // namespace lockscreen

namespace ui {

void show_lock(uint32_t wait_ms, const std::string& label, int digits, bool owner_key) {
    if (!s_obj) return;
    s_label = label.empty() ? "Enter PIN" : label;
    s_shown_label = s_label;
    s_digits = s_base_digits = digits == 8 ? 8 : 4;
    s_owner_key = owner_key && s_digits == 4;
    s_owner_down = false;
    s_typed.clear();
    s_full_at = s_shake_at = s_wrong_at = s_sent_at = 0;
    s_flash = s_key = -1;
    s_wait_until = wait_ms ? lv_tick_get() + wait_ms : 0;
    s_shown_secs = -1;
    lv_obj_move_foreground(s_obj);
    if (lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
        clear_overlays();  // the panel, the settings, the chooser and the tutorial go: nothing waits under it
        panel_changed();
    }
    redraw();
}

void hide_lock() {
    if (!s_obj || lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    s_typed.clear();
    s_key = -1;
    s_full_at = s_sent_at = 0;
    panel_changed();
}

bool lock_shown() { return s_obj && !lv_obj_has_flag(s_obj, LV_OBJ_FLAG_HIDDEN); }

void lock_wrong(uint32_t wait_ms) {
    s_typed.clear();
    s_full_at = s_sent_at = 0;
    s_shake_at = s_wrong_at = lv_tick_get();
    if (wait_ms) {
        s_wait_until = lv_tick_get() + wait_ms;
        s_shown_secs = -1;
    }
    redraw();
}

}  // namespace ui
