// The puck's levels on the home screens (ui.h set_levels). Normal mode: a pull tab at the top edge, Wi-Fi and
// battery in a capsule (and an amber mic-off glyph before them while the microphone is off: it stays off until it
// is turned back on, so the home screen says so), bright for 6 s after a touch or a wake and then dim in the same
// place (nothing new stays lit at full brightness), with a glance at the levels, big, when the screen wakes; a
// provider's own screen gets the same tab at the top, round a disc or not, so every assistant shows them in one place.
// The Jarvis HUD (ui.cpp) shows them its own way, and a provider's screen (SceneView::levels) may also show them in
// its own way.
// The tab is an object of its own, the size of what it draws: a change repaints that area alone.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

ui::Levels s_lv;
bool s_set = false;  // set_levels has been called: until then there is nothing to show

lv_obj_t* s_tab = nullptr;  // the tab, the glance and the low percent

// The tab's object: the glance is the widest thing in it, the low percent the lowest.
constexpr int TAB_BOX_W = 260, TAB_BOX_H = 110;

constexpr uint32_t GLANCE_MS = 2090;  // the glance, then the tab fading in over its end
constexpr uint32_t BRIGHT_MS = 6000;  // the tab stays bright this long after a touch or a wake
constexpr uint32_t FADE_MS = 450;     // bright to rest, and back
constexpr uint32_t FAN_MS = 300;      // connecting: one more arc of the fan each step

float s_bump_dx = 0, s_bump_dy = 0;  // tab_bump
int s_bump_bars = -1;

uint32_t s_woke_at = 0;
bool s_glancing = false;
float s_bright = 1;      // 0 at rest (dim) .. 1 bright
uint32_t s_ticked_at = 0;
float s_pull = 0;

// What each part showed when it was last drawn: a change repaints it.
struct TabKey {
    ui::Levels lv;
    int bright, in, glance, fan, pull, text_sz, bump_x, bump_y, bump_bars;
    bool shown, convo, mic_off;
    bool operator==(const TabKey&) const = default;
};
TabKey s_tab_drawn{};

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

// Where the Wi-Fi icon goes in a tab of width w: (the middle of what the tab holds) - 28, or the middle alone.
float wifi_x_for(bool chg, float pct_w, float mic_w) {
    const float x = CX - (chg ? 13 : 0) - pct_w / 2 + mic_w / 2;
    return has_battery() ? x - 28 : x;
}

// The tab's top (TAB_TOP) is the same bright or at rest: dimming doesn't move it. The capsule stays whole inside the
// round edge, 10 px or more from it. A swipe down starts anywhere at the top of the screen, not on the capsule alone;
// a tap opens the panel on the capsule (ui.cpp). Stretched by a finger, the capsule grows down and its icons stay up.
using status::TAB_H;
using status::TAB_TOP;
using status::TAB_W;
constexpr float MIC_W = 36;  // the mic-off glyph's place in the tab

float tab_pct_width(bool bright) {
    if (!bright || !status::battery_low() || !ui::disc_scene()) return 0;
    lv_point_t sz;
    lv_text_get_size(&sz, pct_text(), text_font(), 0, 4, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return 8.0f + sz.x;
}

float tab_w_for(bool bright) {
    const bool wifi = has_wifi(), batt = has_battery(), chg = charging();
    const float pct_w = tab_pct_width(bright), mic_w = ui::mic_off() ? MIC_W : 0;
    return (wifi && batt ? TAB_W : TAB_W - 40) + (chg ? 26 : 0) + pct_w + mic_w;
}

void draw_tab(Painter& p, bool bright, float full_alpha = -1) {
    const bool wifi = has_wifi(), batt = has_battery(), chg = charging();
    // The low percent goes under the tab, but round a disc that's on the disc itself: there it goes in the tab, after
    // the battery.
    const bool low = bright && status::battery_low(), pct_in = low && ui::disc_scene();
    const float pct_w = pct_in ? 8 + (float)p.text_w(pct_text()) : 0, mic_w = ui::mic_off() ? MIC_W : 0;
    const float w = (wifi && batt ? TAB_W : TAB_W - 40) + (chg ? 26 : 0) + pct_w + mic_w, h = TAB_H + s_pull,
                top = TAB_TOP, cy = top + TAB_H / 2;
    p.ox += s_bump_dx, p.oy += s_bump_dy;  // knocked out of place (tab_bump)
    p.rect(CX - w / 2, top, w, h, TAB_H / 2, 0x0B0B0D);
    p.frame(CX - w / 2, top, w, h, TAB_H / 2, 2, bright ? G3 : G4);
    const uint32_t c = bright ? WHITE : G2;
    const float x = CX - (chg ? 13 : 0) - pct_w / 2 + mic_w / 2;
    const float wx = batt ? x - 28 : x, bx = wifi ? x + 24 : x;
    // Amber at rest too, a little dimmer: it is the one thing on the tab that is about privacy.
    if (mic_w) p.mic((wifi ? wx : bx) - MIC_W - 2, cy, 30, AMBER, bright ? 255 : 170, true);
    if (wifi) {
        const ui::Wifi lv = s_bump_bars >= 3 ? ui::Wifi::Good : s_bump_bars == 2 ? ui::Wifi::Fair : s_bump_bars == 1 ? ui::Wifi::Weak : s_lv.wifi;
        p.wifi(wx, cy - 1, 30, status::fan(lv), c, 255, status::fan_t());
    }
    if (batt) {
        const float saved = p.alpha;
        if (full_alpha >= 0 && status::battery_low()) p.alpha = full_alpha;
        p.battery(bx, cy, 36, s_lv.battery, chg, c);
        p.alpha = saved;
    }
    if (chg) p.bolt(bx + 34, cy, 22, GREEN);
    if (pct_in) p.text(bx + 18 + 8, cy, pct_text(), RED, text_font(), 255, -1);
    else if (low) p.text(CX, top + h + 8 + text_line_h() / 2.0f, pct_text(), RED);
    p.ox -= s_bump_dx, p.oy -= s_bump_dy;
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
    return s_set && (has_wifi() || has_battery()) && ui::tab_home() && !wizard::shown() && !ui::hold_ring_shown();
}

// How far the tab has faded in after a wake: it comes as the glance goes.
float tab_in() { return s_glancing ? ease(seg((float)since_wake(), 1570, 2090)) : 1.0f; }

void tab_draw_cb(lv_event_t* e) {
    // The quick panel's dial has the top of the screen for its own status: the tab goes with its first pixels.
    const float under = 1 - seg(shade::disc(), 0, 0.12f);
    if (!tab_shown() || under <= 0) return;
    Painter p{lv_event_get_layer(e)};
    const float in = tab_in() * under;
    if (conversation()) {  // dimmed while talking: there, but not competing with the face; low battery stays full red
        p.alpha = 0.68f * in;
        draw_tab(p, false, in);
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
    refresh();
}

int tab_width() {
    if (!tab_shown()) return TAB_W;
    return (int)std::lround(tab_w_for(!conversation() && s_bright > 0));
}

void refresh() {
    if (!s_tab) return;
    if (s_glancing && conversation()) s_glancing = false;  // never over a conversation
    show(s_tab, tab_shown());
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
    // Defer tab repaints while pages are swiping (unless pulling the tab down) so LVGL does not merge the top tab
    // into the swipe band and push the frame past the panel's 60 Hz scan.
    if (ui::pages_moving() && s_pull <= 0) return;

    const TabKey tk{s_lv, (int)(s_bright * 255), (int)(tab_in() * 255), s_glancing ? (int)since_wake() / 33 : -1,
                    status::fan_step(), (int)s_pull, paint::text_size(), (int)s_bump_dx, (int)s_bump_dy, s_bump_bars,
                    tab_shown(), conversation(), ui::mic_off()};
    if (!(tk == s_tab_drawn)) {
        s_tab_drawn = tk;
        static bool s_was_tall = true;
        const bool tall = s_pull > 0 || status::battery_low() || s_bump_dy > 0;
        if (tall || s_was_tall) {
            lv_obj_invalidate(s_tab);
        } else {
            lv_area_t a;
            lv_obj_get_coords(s_tab, &a);
            a.y2 = std::min<int32_t>(a.y2, a.y1 + 84);
            lv_obj_invalidate_area(s_tab, &a);
        }
        s_was_tall = tall;
    }
}

const ui::Levels& levels() { return s_lv; }
bool levels_set() { return s_set; }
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
    return TAB_TOP + TAB_H + 22 + (bright && battery_low() && !ui::disc_scene() ? text_line_h() + 8 : 0);  // the percent under it
}

bool news_shown() { return !s_glancing && !conversation(); }

void tab_pull(float px) {
    s_pull = std::max(0.0f, px);
    tick();
}

void tab_bump(float dx, float dy, int bars) {
    s_bump_dx = dx, s_bump_dy = dy, s_bump_bars = bars;
    tick();
}

bool wifi_spot(float* x, float* y) {
    if (!tab_shown() || !has_wifi()) return false;
    const bool bright = !conversation() && s_bright > 0;
    const float pct_w = tab_pct_width(bright);
    *x = wifi_x_for(charging(), pct_w, ui::mic_off() ? MIC_W : 0);
    *y = TAB_TOP + TAB_H / 2.0f - 1;
    return true;
}

void woke() {
    s_woke_at = lv_tick_get();
    s_bright = 1;
    s_glancing = !conversation();
    refresh();
}

void glance_off() {
    if (!s_glancing) return;
    s_glancing = false;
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
