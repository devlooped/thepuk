// The puck's levels on the home screens (ui.h set_levels). Normal mode: a pull tab at the top edge, Wi-Fi and
// battery in a capsule, bright for 6 s after a touch or a wake and then dim in the same place (nothing new
// stays lit at full brightness), with a glance at the levels, big, when the screen wakes; a provider's own screen
// gets the same tab, unless it is drawn round a disc (ui.h CustomScene::disc_r): then a line under
// the disc. The Jarvis HUD (ui.cpp) and a provider's screen (SceneView::levels) may also show them in their own way.
// Each part is an object of its own, the size of what it draws: a change repaints that area alone.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

ui::Levels s_lv;
bool s_set = false;  // set_levels has been called: until then there is nothing to show

lv_obj_t* s_tab = nullptr;    // normal mode: the tab, the glance and the low percent
lv_obj_t* s_under = nullptr;  // a disc scene: the line under the disc

// The tab's object: the glance is the widest thing in it, the low percent the lowest.
constexpr int TAB_BOX_W = 260, TAB_BOX_H = 110;
constexpr int UNDER_H = 56;  // the line under the disc: its height, and its middle (CustomScene::levels_y)
int s_under_y = 0;

constexpr uint32_t GLANCE_MS = 2090;  // the glance, then the tab fading in over its end
constexpr uint32_t BRIGHT_MS = 6000;  // the tab stays bright this long after a touch or a wake
constexpr uint32_t FADE_MS = 450;     // bright to rest, and back
constexpr uint32_t FAN_MS = 300;      // connecting: one more arc of the fan each step

uint32_t s_woke_at = 0;
bool s_glancing = false;
float s_bright = 1;      // 0 at rest (dim) .. 1 bright
uint32_t s_ticked_at = 0;
float s_pull = 0;

// What each part showed when it was last drawn: a change repaints it.
struct TabKey {
    ui::Levels lv;
    int bright, in, glance, fan, pull;
    bool shown, convo;
    bool operator==(const TabKey&) const = default;
};
TabKey s_tab_drawn{};
struct UnderKey {
    ui::Levels lv;
    int what;
    bool operator==(const UnderKey&) const = default;
};
UnderKey s_under_drawn{};

uint32_t since_wake() { return lv_tick_elaps(s_woke_at); }
bool conversation() { return ui::face() != ui::Face::Idle || ui::layout() == ui::Layout::Convo; }
bool has_wifi() { return s_lv.wifi != ui::Wifi::None; }
bool has_battery() { return s_lv.battery >= 0; }
bool charging() { return has_battery() && s_lv.charging; }

const char* pct_text() {
    static char b[16];
    std::snprintf(b, sizeof(b), "%d%%", std::clamp(s_lv.battery, 0, 100));
    return b;
}
uint32_t pct_color(uint32_t normal) { return charging() ? GREEN : status::battery_low() ? RED : normal; }

// The tab's top, the same bright or at rest: dimming doesn't move it. The capsule stays whole inside the round edge,
// 10 px or more from it. Its touch area (a later swipe down) is the whole top of the screen, not the capsule.
// Stretched by a finger, the capsule grows down and its icons stay up.
constexpr float TAB_TOP = 18;

void draw_tab(Painter& p, bool bright) {
    const bool wifi = has_wifi(), batt = has_battery(), chg = charging();
    const float w = (wifi && batt ? 124 : 84) + (chg ? 26 : 0), h = 44 + s_pull, top = TAB_TOP, cy = top + 22;
    p.rect(CX - w / 2, top, w, h, 22, 0x0B0B0D);
    p.frame(CX - w / 2, top, w, h, 22, 2, bright ? G3 : G4);
    const uint32_t c = bright ? WHITE : G2;
    const float x = CX - (chg ? 13 : 0);
    const float wx = batt ? x - 28 : x, bx = wifi ? x + 24 : x;
    if (wifi) p.wifi(wx, cy - 1, 30, status::fan(s_lv.wifi), c, 255, status::fan_t());
    if (batt) p.battery(bx, cy, 36, s_lv.battery, chg, c);
    if (chg) p.bolt(bx + 34, cy, 22, GREEN);
    if (bright && status::battery_low()) p.text(CX, top + h + 20, pct_text(), RED);
}

// The glance: Wi-Fi, battery and percent, big, for 2 s after a wake. ms: since the wake.
void draw_glance(Painter& p, uint32_t ms) {
    const float in = ease(seg((float)ms, 0, 250)), out = ease(seg((float)ms, 1480, 1950));
    const int opa = (int)(255 * in * (1 - out));
    if (opa <= 0) return;
    const float y = lerp(34, 50, in);
    const bool wifi = has_wifi(), batt = has_battery();
    const char* pct = pct_text();
    const float tw = batt ? (float)p.text_w(pct, &font_rsvp_38) : 0;
    const float total = (wifi ? 44 : 0) + (wifi && batt ? 18 : 0) + (batt ? 60 + 12 + tw : 0);
    float x = CX - total / 2;
    if (wifi) {
        p.wifi(x + 22, y, 44, status::fan(s_lv.wifi), WHITE, opa, status::fan_t());
        x += 44 + 18;
    }
    if (batt) {
        p.battery(x + 28, y + 2, 54, s_lv.battery, charging(), WHITE, opa);
        p.text(x + 72, y + 2, pct, pct_color(WHITE), &font_rsvp_38, opa, -1);
    }
}

bool tab_shown() {
    return s_set && (has_wifi() || has_battery()) && ui::tab_home() && !wizard::shown();
}

// How far the tab has faded in after a wake: it comes as the glance goes.
float tab_in() { return s_glancing ? ease(seg((float)since_wake(), 1570, 2090)) : 1.0f; }

void tab_draw_cb(lv_event_t* e) {
    // The quick panel's dial has the top of the screen for its own status: the tab goes with its first pixels.
    const float under = 1 - seg(shade::disc(), 0, 0.12f);
    if (!tab_shown() || under <= 0) return;
    Painter p{lv_event_get_layer(e)};
    const float in = tab_in() * under;
    if (conversation()) {  // dimmed while talking: there, but not competing with the face
        p.alpha = 0.45f * in;
        draw_tab(p, false);
        return;
    }
    if (s_glancing && under >= 1) draw_glance(p, since_wake());
    const float b = ease(s_bright);
    if (b < 1) {
        p.alpha = in * (1 - b);
        draw_tab(p, false);
    }
    if (b > 0) {
        p.alpha = in * b;
        draw_tab(p, true);
    }
}

// What goes under the disc: 0 nothing, 1 the struck Wi-Fi, 2 the low percent, 3 the levels.
int under_what() {
    // A hint's place; the disc grows in a talk; the dial's arcs and names, or the settings' value, are there.
    if (!s_set || !ui::disc_scene() || ui::hint_shown() || conversation() || shade::shown() || wizard::shown()) return 0;
    if (s_lv.wifi == ui::Wifi::Lost) return 1;
    if (status::battery_low()) return 2;
    return s_glancing && (has_wifi() || has_battery()) ? 3 : 0;
}

void under_draw_cb(lv_event_t* e) {
    const int what = under_what();
    if (!what) return;
    Painter p{lv_event_get_layer(e)};
    if (what == 1) {
        p.wifi(CX, s_under_y, 40, paint::Wifi::Lost, WHITE);
    } else if (what == 2) {
        p.text(CX, s_under_y, pct_text(), RED, &font_rsvp_38);
    } else {
        // Wi-Fi, then the battery with its number, so the percent can't be read as the signal's.
        const bool wifi = has_wifi(), batt = has_battery();
        const float tw = batt ? (float)p.text_w(pct_text(), &font_rsvp_38) : 0;
        const float total = (wifi ? 32 : 0) + (wifi && batt ? 30 : 0) + (batt ? 44 + 14 + tw : 0);
        float x = CX - total / 2 - (wifi && batt ? 13 : 0);  // as drawn: the row sits a little left of the middle
        if (wifi) {
            p.wifi(x + 16, s_under_y - 1, 32, status::fan(s_lv.wifi), WHITE, 255, status::fan_t());
            x += 32 + 30;
        }
        if (batt) {
            p.battery(x + 22, s_under_y, 44, s_lv.battery, charging(), WHITE);
            p.text(x + 44 + 14, s_under_y, pct_text(), pct_color(WHITE), &font_rsvp_38, 255, -1);
        }
    }
}

lv_obj_t* make_part(lv_obj_t* parent, int x, int y, int w, int h, lv_event_cb_t cb) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);  // taps and swipes reach the home screen under it
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_add_event_cb(o, cb, LV_EVENT_DRAW_MAIN, nullptr);
    return o;
}

void show(lv_obj_t* o, bool on) {
    if (!o) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

}  // namespace

namespace status {

void init(lv_obj_t* screen) {
    s_tab = make_part(screen, CX - TAB_BOX_W / 2, 0, TAB_BOX_W, TAB_BOX_H, tab_draw_cb);
    s_under = make_part(screen, 0, 0, W, UNDER_H, under_draw_cb);
    refresh();
}

void refresh() {
    if (!s_tab) return;
    if (s_glancing && conversation()) s_glancing = false;  // never over a conversation
    show(s_tab, tab_shown());
    const ui::CustomScene* disc = ui::disc_scene();
    if (disc && disc->levels_y != s_under_y) {
        s_under_y = disc->levels_y;
        lv_obj_set_y(s_under, s_under_y - UNDER_H / 2);
    }
    show(s_under, disc != nullptr);
    tick();
}

void tick() {
    if (!s_tab) return;
    const uint32_t now = lv_tick_get(), dt = s_ticked_at ? lv_tick_diff(now, s_ticked_at) : 0;
    s_ticked_at = now;
    if (s_glancing && (since_wake() >= GLANCE_MS || conversation())) s_glancing = false;
    // Bright while touched in the last 6 s (LVGL's input activity) or woken in them; the change fades.
    const bool bright = lv_display_get_inactive_time(nullptr) < BRIGHT_MS || since_wake() < BRIGHT_MS;
    const float step = (float)dt / FADE_MS;
    s_bright = bright ? std::min(1.0f, s_bright + step) : std::max(0.0f, s_bright - step);

    const TabKey tk{s_lv, (int)(s_bright * 255), (int)(tab_in() * 255), s_glancing ? (int)since_wake() / 33 : -1,
                    status::fan_step(), (int)s_pull, tab_shown(), conversation()};
    if (!(tk == s_tab_drawn)) {
        s_tab_drawn = tk;
        lv_obj_invalidate(s_tab);
    }
    const int what = under_what();
    const UnderKey uk{s_lv, what == 3 ? what * 16 + status::fan_step() + 1 : what};
    if (!(uk == s_under_drawn)) {
        s_under_drawn = uk;
        lv_obj_invalidate(s_under);
    }
}

const ui::Levels& levels() { return s_lv; }
bool glance() { return s_glancing; }
bool battery_low() { return s_lv.battery_low(); }

paint::Wifi fan(ui::Wifi w) {
    switch (w) {
        case ui::Wifi::Weak: return paint::Wifi::Weak;
        case ui::Wifi::Fair: return paint::Wifi::Fair;
        case ui::Wifi::Good: return paint::Wifi::Good;
        case ui::Wifi::Connecting: return paint::Wifi::Connecting;
        case ui::Wifi::Lost: return paint::Wifi::Lost;
        default: return paint::Wifi::Off;
    }
}
int fan_step() { return s_lv.wifi == ui::Wifi::Connecting ? (int)(lv_tick_get() / FAN_MS % 4) : -1; }
float fan_t() { return (float)(lv_tick_get() % (4 * FAN_MS)) / (4 * FAN_MS); }

int news_y() {
    if (!tab_shown()) return 38;  // no tab: at the top, above the raised face
    const bool bright = s_bright >= 0.5f && ui::layout() != ui::Layout::Convo;
    return (int)TAB_TOP + 44 + 22 + (bright && battery_low() ? 30 : 0);
}

bool news_shown() { return !s_glancing && !conversation(); }

void tab_pull(float px) {
    s_pull = std::max(0.0f, px);
    tick();
}

void woke() {
    s_woke_at = lv_tick_get();
    s_bright = 1;
    s_glancing = !conversation();
    refresh();
}

}  // namespace status

namespace ui {

void set_levels(const Levels& l) {
    if (s_set && l == s_lv) return;
    s_lv = l;
    s_set = true;
    status::refresh();
}

}  // namespace ui
