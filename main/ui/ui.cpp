#include "ui.h"
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>
#include "audio.h"
#include "board.h"
#include "photos.h"
#include "bots.h"
#include "esp_random.h"
#include "ext.h"
#include "paint.h"
#include "provider.h"
#include "shapes.h"
#include "src/core/lv_obj_event_private.h"  // lv_cover_check_info_t (set_covered)
#include "src/display/lv_display_private.h"  // disp->inv_areas (clip pre-SCROLL_BEGIN press invalidation)
#include "src/misc/lv_area_private.h"       // lv_area_intersect
#include "posed.h"
#include "ring.h"
#include "ui_parts.h"
#include "charge.h"

namespace {

constexpr int W = board::LCD_W;
constexpr int H = board::LCD_H;
constexpr float PI = 3.14159265f;

// Geometry (466x466 round panel), measured from the reference video.
constexpr float BRIEF_BODY = 208.0f;
constexpr float BRIEF_CY = 182.0f;  // raised over a status line, 10 px or more under the levels' tab (status.cpp)
constexpr float GROUP_CY = 140.0f;
constexpr float CONVO_BODY = 112.0f;
constexpr float CONVO_CX = 92.0f;
constexpr float CONVO_CY = 233.0f;
constexpr int STATUS_Y = 310, STATUS_W = 380;  // the status line's first line, centred there, and how wide it wraps
// How far inside the round screen's edge words stay (paint::fits_round), where a layout sees to it.
constexpr float FIT_INSET = 4;
constexpr int PILL_W = 310;
constexpr int PILL_H = 74;
constexpr int PILL_Y_BRIEF = 322;
constexpr int PILL_Y_GROUP = 292;
constexpr int PILL_Y_CONVO = 122;  // above the face and wave
constexpr int WAVE_X = 152;
constexpr int WAVE_W = 276;
constexpr int WAVE_H = 100;
constexpr int WAVE_BARS = 31;
constexpr int BAR_W = 5;
constexpr int BAR_STEP = 9;
constexpr uint32_t ORP_COLOR = 0xFF5A7A;  // fallback when no bot page is shown
constexpr int NEWS_DOT = 22;    // "answer waiting" dot on a bot's page

struct Member {
    Shape shape;
    uint32_t color;
    float tilt;
    std::string agent;  // agent id: its custom picture (photos::get) replaces the shape and eyes
};

struct Page {
    ui::Scene scene = ui::Scene::Bots;
    ui::PageStyle style = ui::PageStyle::Grok;
    const ext::PageRenderer* renderer = nullptr;  // Scene::Bots with PageStyle::Custom
    const ui::CustomScene* custom = nullptr;      // Scene::Custom
    lv_obj_t* tile = nullptr;
    lv_obj_t* av = nullptr;        // avatar, HUD, or custom scene canvas on primary tile
    lv_obj_t* clone_av = nullptr;  // canvas on wrap-around clone tile (pages 0 and N-1 when N >= 2)
    std::vector<Member> members;   // Scene::Bots: 1 = single bot; 2 = group (back, front)
    std::string name;              // drawn under group avatars and in the lower-rim page indicator
    uint32_t color = 0;
    std::string id;                // news-dot match key
    lv_obj_t* dot = nullptr;       // an answer is waiting (set_news)
    lv_obj_t* clone_dot = nullptr; // answer-waiting dot on wrap-around clone tile
};

struct AnimState {
    float lay = 0;  // 0 brief .. 1 convo
    float blink = 0;
    uint32_t blink_start = 0;
    uint32_t next_blink = 0;
    bool double_blink = false;
    float look_x = 0, look_y = 0, look_tx = 0, look_ty = 0;
    uint32_t next_look = 0;
    float level = 0;
    float think = 0;  // morph progress
    bool think_exit = false;
    float send = -1;  // sending: the dots' fill as drawn (follows s_send), -1 when not sending
    uint32_t t0 = 0;
    // PageStyle::Custom only: the voices as its page shows them (yours, the agent's) and how much each face shows.
    float mic = 0, reply = 0;
    float w[4] = {1, 0, 0, 0};
};

ui::Callbacks s_cb{};
std::vector<Page> s_pages;
std::vector<std::string> s_news;  // agent ids whose page shows the dot
int s_page = 0;
ui::Layout s_layout = ui::Layout::Brief;
ui::Face s_face = ui::Face::Idle;
// Sending (set_sending): you stopped talking and what you said is still going up, 0..1; -1 otherwise.
float s_send = -1;
bool sending() { return s_send >= 0 && s_face == ui::Face::Listen; }
AnimState s_a;
bool s_scrolling = false;
// Defaults used by the 0-arg build() and before init(). Per-page values live on Page.
ui::Scene s_default_scene = ui::Scene::Bots;
const ui::CustomScene* s_default_custom = nullptr;
ui::PageStyle s_default_style = ui::PageStyle::Grok;
// Renderers whose keep() currently holds cached avatars; any that leaves the carousel is released on keep_near().
std::vector<const ext::PageRenderer*> s_kept_renderers;

const Page* active_page() {
    return (s_page >= 0 && s_page < (int)s_pages.size()) ? &s_pages[s_page] : nullptr;
}
ui::Scene cur_scene() {
    const Page* p = active_page();
    return p ? p->scene : s_default_scene;
}
const ui::CustomScene* cur_custom() {
    const Page* p = active_page();
    if (p) return p->scene == ui::Scene::Custom ? p->custom : nullptr;
    return s_default_scene == ui::Scene::Custom ? s_default_custom : nullptr;
}
bool cur_jarvis() { return cur_scene() == ui::Scene::Jarvis; }
ui::PageStyle cur_style() {
    const Page* p = active_page();
    return p ? p->style : s_default_style;
}
const ext::PageRenderer* page_renderer(int idx) {
    if (idx < 0 || idx >= (int)s_pages.size()) return nullptr;
    const Page& pg = s_pages[idx];
    return (pg.scene == ui::Scene::Bots && pg.style == ui::PageStyle::Custom) ? pg.renderer : nullptr;
}
// When there are 2+ pages, column 0 holds a clone of page N-1 and column N+1 holds a clone of page 0,
// so swiping past either end wraps smoothly and snaps back to the primary column once settled.
bool has_wrap() { return s_pages.size() >= 2; }
int tile_col(int idx) { return has_wrap() ? idx + 1 : idx; }
int tile_count() { return has_wrap() ? (int)s_pages.size() + 2 : (int)s_pages.size(); }
int col_to_page(int col) {
    const int n = (int)s_pages.size();
    if (n == 0) return 0;
    if (!has_wrap()) return std::clamp(col, 0, n - 1);
    if (col <= 0) return n - 1;
    if (col > n) return 0;
    return col - 1;
}
lv_obj_t* col_av(int col) {
    const int n = (int)s_pages.size();
    if (n == 0) return nullptr;
    const int idx = col_to_page(col);
    if (has_wrap() && (col == 0 || col == n + 1) && s_pages[idx].clone_av) return s_pages[idx].clone_av;
    return s_pages[idx].av;
}
float s_override_mic = -1, s_override_out = -1;  // set_level_override; < 0: live audio levels
bool s_still = false;                            // hold_still: freeze idle motion

lv_obj_t* s_tv = nullptr;
lv_obj_t* s_status = nullptr;
lv_obj_t* s_you = nullptr;
lv_obj_t* s_you_text = nullptr;
lv_obj_t* s_wave = nullptr;
lv_obj_t* s_pill = nullptr;
lv_obj_t* s_pre = nullptr;
lv_obj_t* s_orp = nullptr;
lv_obj_t* s_post = nullptr;
// QR codes in the puck's colours: near-black violet squares on a muted violet tint. Full white on the AMOLED glared
// and phone cameras struggled to read it; violet squares on white (2.3:1) would not scan. The tint was brighter
// (0xA596D9, 6.8:1) until it scanned badly in a dark room: the camera exposes for the dark, the code is the brightest
// thing in view and blows out to white. At about 56% of that light (4.6:1, still dark on light) it glares less.
constexpr uint32_t QR_DARK = 0x0A0812, QR_LIGHT = 0x7D73A6;
// Light margin around the code, about two of its squares: at 6 px (under one square) the corner markers nearly
// touched the black screen, which cameras read as part of the code.
constexpr int QR_QUIET = 14;
lv_obj_t* s_notice = nullptr;
lv_obj_t* s_standby = nullptr;  // show_standby's card
lv_obj_t* s_notice_title = nullptr;
lv_obj_t* s_notice_body = nullptr;
lv_obj_t* s_notice_hint = nullptr;  // the line under a QR, which goes while the hold shows reveal
lv_obj_t* s_notice_mark = nullptr;  // setup mode's mark beside its title
int s_notice_pad = 12;              // the gap between its rows (notice_fit closes it up)
std::string s_notice_text, s_notice_reveal;  // body, and what holding the notice shows instead

bool s_want_status = false, s_want_pill = false, s_want_you = false;
std::string s_status_text;  // the app's (set_status); the tutorial's caption shows in its place while there is one
// The status line's words: the tutorial's caption while there is one (a lesson's words outlast the app's hints and a
// page change), else the app's. Not the label's text, which LVGL cuts with an ellipsis where it ends.
const char* status_words() {
    const char* cap = tutorial::caption();
    return cap ? cap : s_status_text.c_str();
}
int s_news_y = 0;          // where the answer dots are (status::news_y)
bool s_news_shown = true;  // status::news_shown
// Resting height of a single bot's face: the middle of the screen, raised to BRIEF_CY while a status line
// shows under it (most of the time there is none, and a raised face looked off-centre).
float s_brief_cy = 233.0f;

float s_bars[WAVE_BARS] = {};
uint32_t s_last_bar = 0;
lv_area_t s_dirty_prev{};
bool s_dirty_valid = false;

float frand() { return (esp_random() & 0xFFFF) / 65535.0f; }
// The clock of the bots' idle motion, in seconds: the bob, the tilt, a group's wobble, a photo's ring, a custom avatar's
// rig. Stopped for a picture (hold_still). It is read once a tick (anim_tick), so every strip of a frame shows the
// same moment, and it stands still while a swipe moves the pages: the faces slide as they are, none is remade in
// a new pose mid-swipe (posed.h), and they go on from where they were when the page has arrived.
uint32_t s_anim_ms = 0, s_anim_at = 0;
void anim_tick() {
    const uint32_t now = lv_tick_get();
    if (!s_scrolling) s_anim_ms += now - s_anim_at;
    s_anim_at = now;
}
float idle_t() { return s_still ? 0.0f : s_anim_ms / 1000.0f; }
float lerp(float a, float b, float t) { return a + (b - a) * t; }
float approach(float v, float target, float rate) { return v + (target - v) * rate; }

lv_color_t hex(uint32_t c) { return lv_color_hex(c); }
lv_color_t darken(uint32_t c, float k) {
    return lv_color_make((uint8_t)(((c >> 16) & 0xFF) * k), (uint8_t)(((c >> 8) & 0xFF) * k), (uint8_t)((c & 0xFF) * k));
}

bool is_group(int idx) {
    return idx >= 0 && idx < (int)s_pages.size() && s_pages[idx].scene == ui::Scene::Bots &&
           s_pages[idx].members.size() > 1;
}

// ---------------------------------------------------------------- avatar ---

struct Pose {
    float cx, cy, size;
    float dial;  // how far the quick panel's dial is open round this face (shade::disc), 0 when it isn't
    float look_x, look_y, blink, level, think, tsec;
    float send;  // >= 0: the dots are outlines filling up as the upload goes (no pulse)
    bool think_exit;
    float lay;
    float tilt;  // an extension turns it (ui::FaceFx), degrees
};

// A bot's custom picture: a round image about the size of a round body, in a ring of its colour. No eyes and no tilt
// (a turned photo looks off); the ring carries the state instead: it breathes while idle, and grows and brightens
// with the voice while listening or speaking (level), while the picture itself pulses with the face as shapes do.
constexpr float PHOTO_K = 0.86f;  // picture diameter / body size

// A picture ready-made in its pose (posed.h), copied as it is: its top-left corner at (x, y).
void draw_posed(lv_layer_t* layer, const lv_image_dsc_t* img, int32_t x, int32_t y, lv_opa_t opa) {
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    d.opa = opa;
    lv_area_t a = {x, y, x + (int32_t)img->header.w - 1, y + (int32_t)img->header.h - 1};
    const lv_area_t& c = layer->_clip_area;  // nothing of it in this strip: not handed to LVGL (off_strip)
    if (a.x2 < c.x1 || a.x1 > c.x2 || a.y2 < c.y1 || a.y1 > c.y2) return;
    lv_draw_image(layer, &d, &a);
}

// slot: the picture's place on screen for its ready-made pose (posed.h: a page and a member of it); -1: none,
// LVGL scales and turns it (a picture drawn once, not a page's).
void draw_photo(lv_layer_t* layer, const lv_image_dsc_t* img, float cx, float cy, float size, lv_opa_t opa, int slot = -1) {
    const int n = (int)img->header.w;
    if (slot >= 0) {
        int ox, oy;
        const float k = size * PHOTO_K / n;
        if (const lv_image_dsc_t* ready = posed::get((uint32_t)slot, img, k, k, 0, n / 2, n / 2, &ox, &oy)) {
            draw_posed(layer, ready, (int32_t)lroundf(cx) + ox, (int32_t)lroundf(cy) + oy, opa);
            return;
        }
    }
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    d.scale_x = d.scale_y = (int32_t)(size * PHOTO_K / n * 256.0f + 0.5f);
    d.pivot.x = n / 2;
    d.pivot.y = n / 2;
    d.opa = opa;
    d.antialias = 1;
    lv_area_t a;
    a.x1 = (int32_t)lroundf(cx) - n / 2;
    a.y1 = (int32_t)lroundf(cy) - n / 2;
    a.x2 = a.x1 + n - 1;
    a.y2 = a.y1 + n - 1;
    lv_draw_image(layer, &d, &a);
}

void draw_ring(lv_layer_t* layer, uint32_t color, float cx, float cy, float size, float level, float t, lv_opa_t opa) {
    const float r = size * PHOTO_K * 0.5f + 7.0f + 5.0f * level;
    const float breathe = 0.5f + 0.5f * std::sin(t * 2 * PI / 3.4f);
    auto arc = [&](float radius, float width, float o) {
        lv_draw_arc_dsc_t d;
        lv_draw_arc_dsc_init(&d);
        d.color = hex(color);
        d.width = (int32_t)lroundf(width);
        d.center.x = (int32_t)lroundf(cx);
        d.center.y = (int32_t)lroundf(cy);
        d.radius = (uint16_t)lroundf(radius);
        d.start_angle = 0;
        d.end_angle = 360;
        d.opa = (lv_opa_t)std::clamp(o * opa / 255.0f, 0.0f, 255.0f);
        lv_draw_arc(layer, &d);
    };
    if (level > 0.02f) arc(r + 4.0f + 3.0f * level, 6.0f + 4.0f * level, 70.0f * level);  // soft glow outside
    arc(r + 2.0f, 4.0f + 2.0f * level, 160.0f + 40.0f * breathe * (1.0f - level) + 95.0f * level);
}

void draw_body(lv_layer_t* layer, const Member& m, float cx, float cy, float size, float rot, lv_opa_t opa,
               int slot = -1, bool opaque_on_black = false) {
    if (const lv_image_dsc_t* ph = photos::get(m.agent)) {
        if (size >= 1) draw_photo(layer, ph, cx, cy, size, opa, slot);
        return;
    }
    const lv_image_dsc_t* img = shapes::body(m.shape, m.color);
    if (!img || size < 1) return;
    const int n = shapes::IMG_SIZE;
    if (slot >= 0) {
        int ox, oy;
        const float k = size * shapes::span(m.shape) / n;
        if (const lv_image_dsc_t* ready =
                posed::get((uint32_t)slot, img, k, k, rot, n / 2, n / 2, &ox, &oy, opaque_on_black)) {
            draw_posed(layer, ready, (int32_t)lroundf(cx) + ox, (int32_t)lroundf(cy) + oy, opa);
            return;
        }
    }
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    d.scale_x = d.scale_y = (int32_t)(size * shapes::span(m.shape) / n * 256.0f + 0.5f);
    if (std::fabs(rot) > 0.3f) d.rotation = (int32_t)(rot * 10.0f);
    d.pivot.x = n / 2;
    d.pivot.y = n / 2;
    d.opa = opa;
    d.antialias = 1;
    lv_area_t a;
    a.x1 = (int32_t)lroundf(cx) - n / 2;
    a.y1 = (int32_t)lroundf(cy) - n / 2;
    a.x2 = a.x1 + n - 1;
    a.y2 = a.y1 + n - 1;
    lv_draw_image(layer, &d, &a);
}

// Nothing of the box is in the strip of the screen being drawn (paint.cpp `off`: a shape handed to LVGL costs an
// allocation whether the strip shows it or not, so what is outside it isn't handed over).
bool off_strip(const lv_layer_t* layer, float x0, float y0, float x1, float y1) {
    const lv_area_t& c = layer->_clip_area;
    return x1 < c.x1 - 2 || x0 > c.x2 + 2 || y1 < c.y1 - 2 || y0 > c.y2 + 2;
}

void draw_oval(lv_layer_t* layer, float cx, float cy, float w, float h, lv_color_t c, lv_opa_t opa) {
    if (off_strip(layer, cx - w / 2 - 1, cy - h / 2 - 1, cx + w / 2 + 1, cy + h / 2 + 1)) return;
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = c;
    r.bg_opa = opa;
    r.radius = LV_RADIUS_CIRCLE;
    lv_area_t a;
    a.x1 = (int32_t)lroundf(cx - w / 2);
    a.y1 = (int32_t)lroundf(cy - h / 2);
    a.x2 = std::max(a.x1 + 1, (int32_t)lroundf(cx + w / 2) - 1);
    a.y2 = std::max(a.y1 + 1, (int32_t)lroundf(cy + h / 2) - 1);
    lv_draw_rect(layer, &r, &a);
}

void draw_eyes(lv_layer_t* layer, const Member& m, float cx, float cy, float size, float rot, float look_x, float look_y,
               float blink, lv_opa_t opa) {
    if (photos::get(m.agent)) return;  // a picture has its own face
    shapes::EyeLayout e = shapes::eyes(m.shape);
    const float ew = e.w * size;
    const float eh = std::max(2.0f, e.h * size * (1.0f - 0.92f * blink));
    const float rs = std::sin(rot * PI / 180.0f), rc = std::cos(rot * PI / 180.0f);
    const lv_color_t col = darken(m.color, 0.16f);
    for (int side = -1; side <= 1; side += 2) {
        float ex = side * e.spacing * size * 0.5f + (e.look_x + look_x) * size * 0.5f;
        float ey = e.y * size + (e.look_y + look_y) * size * 0.5f;
        float rx = ex * rc - ey * rs, ry = ex * rs + ey * rc;
        draw_oval(layer, cx + rx, cy + ry, ew, eh, col, opa);
    }
}

// A face as the middle of the quick panel's dial: as wide there as a provider's disc is (ui::DISC_DIAL).
constexpr float DIAL_BODY = 100.0f;

// A single bot's size at rest: BRIEF_BODY, unless it is raised over a status line and its shape reaches past the room
// there (a tall one, the Grok Bot app's gem): then it shrinks to fit between the levels' tab and the line, as far as it
// is raised.
constexpr float RAISED_TOP = 74, RAISED_BOTTOM = STATUS_Y - 14;  // 12 px under the tab (status.cpp); over the line
constexpr float BOB = 3;                                          // the rest's sway (pose_for)
float brief_body(int idx, float brief_cy) {
    if (idx < 0 || idx >= (int)s_pages.size() || s_pages[idx].members.size() != 1) return BRIEF_BODY;
    const float raised = std::clamp((H / 2.0f - brief_cy) / (H / 2.0f - BRIEF_CY), 0.0f, 1.0f);
    if (raised <= 0) return BRIEF_BODY;
    float top, bottom;
    shapes::reach(s_pages[idx].members[0].shape, &top, &bottom);
    float fit = BRIEF_BODY;
    if (top < 0) fit = std::min(fit, 2 * (BRIEF_CY - RAISED_TOP - BOB) / -top);
    if (bottom > 0) fit = std::min(fit, 2 * (RAISED_BOTTOM - BRIEF_CY - BOB) / bottom);
    return lerp(BRIEF_BODY, fit, raised);
}

// A tap that did nothing (ui::pulse): the face swells by PULSE_GROW and back over PULSE_MS (tap_pulse: 0..1..0).
constexpr uint32_t PULSE_MS = 150;
constexpr float PULSE_GROW = 0.08f;
uint32_t s_pulse_at = 0;
bool s_pulsing = false;
float tap_pulse() {
    if (!s_pulsing) return 0;
    const uint32_t t = lv_tick_elaps(s_pulse_at);
    if (t >= PULSE_MS) s_pulsing = false;
    return s_pulsing ? std::sin(PI * t / PULSE_MS) : 0;
}

// A finger down on the home screen that may still be a tap (set_pressing): the face squeezes by ui::PRESS_SQUEEZE
// over PRESS_MS, and back as the finger lifts or the touch becomes a swipe or a pull (face_press: 0..1). Not the
// pulse: that says a tap did nothing.
constexpr uint32_t PRESS_MS = 80;
bool s_pressing = false;
uint32_t s_press_at = 0;
float s_press_from = 0;
// Through a swipe it stays as the last frame before it drew it (s_press_drawn): the face's picture is of that
// size, and let go, or squeezed on, it was made again in the swipe's first frame, which that held back 15 ms.
float s_press_drawn = 0, s_press_held = 0;
uint32_t s_frame = 1;  // goes up once a tick, before its frame is drawn
float face_press() {
    if (s_scrolling) return s_press_held;
    const float t = std::min(1.0f, lv_tick_elaps(s_press_at) / (float)PRESS_MS);
    return lerp(s_press_from, s_pressing ? 1.0f : 0.0f, t);
}
bool press_moving() { return lv_tick_elaps(s_press_at) < PRESS_MS; }
void set_pressing(bool on) {
    if (on == s_pressing) return;
    s_press_from = face_press();
    s_pressing = on;
    s_press_at = lv_tick_get();
}

// What an extension makes the home screen's bot do by itself (ext::HomeBot) and wear (ext::Wear); nullptr: nothing.
const ext::HomeBot* s_bot = nullptr;
const ext::Wear* s_wear = nullptr;
ui::FaceFx bot_fx() { return s_bot && s_bot->fx ? s_bot->fx() : ui::FaceFx{}; }
bool bot_moving() { return s_bot && s_bot->moving && s_bot->moving(); }
uint32_t worn_look() { return s_wear && s_wear->look ? s_wear->look() : 0; }  // 0: nothing is worn now

Pose pose_for(int idx) {
    Pose p{};
    const bool active = idx == s_page;
    const AnimState& a = active ? s_a : AnimState{};
    const float brief_cy = is_group(idx) ? GROUP_CY : (active ? s_brief_cy : H / 2.0f);
    const float t = idle_t();
    const ext::PageRenderer* cr = page_renderer(idx);
    p.lay = a.lay;
    if (cr) {  // custom page renderer draws its own voice motion
        p.cx = lerp(W / 2.0f, cr->convo_cx, a.lay);
        p.cy = lerp(brief_cy, cr->convo_cy, a.lay);
        p.size = lerp(cr->rest_brief, cr->rest_convo, a.lay);
    } else {
        p.cx = lerp(W / 2.0f, CONVO_CX, a.lay);
        p.cy = lerp(brief_cy, CONVO_CY, a.lay);
        p.size = lerp(brief_body(idx, brief_cy), CONVO_BODY, a.lay);
        if (active) {
            p.cy += std::sin(t * 2 * PI / 3.4f) * 3.0f * (1.0f - a.lay * 0.6f);
            p.size *= 1.0f + 0.09f * a.level;
        }
    }
    // Under the quick panel's dial the face is its middle: it shrinks where the dial stands.
    p.dial = active ? shade::disc() : 0;
    if (p.dial > 0) {
        p.cx = lerp(p.cx, W / 2.0f, p.dial);
        p.cy = lerp(p.cy, H / 2.0f, p.dial);
        p.size = lerp(p.size, cr ? W * ui::DISC_DIAL / cr->extent : DIAL_BODY, p.dial);
    }
    if (active) p.size *= (1.0f + PULSE_GROW * tap_pulse()) * (1.0f - ui::PRESS_SQUEEZE * face_press());
    if (active) {  // the cable's moment (ui::charge): lightning shakes it
        const charge::Fx f = charge::fx();
        p.cx += f.dx, p.cy += f.dy, p.size *= 1 + f.grow;
    }
    const ui::FaceFx al = active ? bot_fx() : ui::FaceFx{};  // what an extension makes it do by itself
    p.cx += al.dx, p.cy += al.dy, p.size *= 1 + al.grow, p.tilt = al.tilt;
    p.look_x = lerp(a.look_x, al.lx, al.look);
    p.look_y = lerp(a.look_y, al.ly, al.look);
    p.blink = std::max(a.blink, al.shut);
    p.level = a.level;
    p.think = a.think;
    p.think_exit = a.think_exit;
    p.send = active ? a.send : -1;
    p.tsec = (lv_tick_get() - a.t0) / 1000.0f;
    return p;
}

bool worn_area(int idx, const Pose& p, lv_area_t* a);
void add_area(lv_area_t* a, const lv_area_t& b) {
    a->x1 = std::min(a->x1, b.x1), a->y1 = std::min(a->y1, b.y1), a->x2 = std::max(a->x2, b.x2), a->y2 = std::max(a->y2, b.y2);
}
lv_area_t avatar_bounds(int idx, const Pose& p) {
    if (const ext::PageRenderer* cr = page_renderer(idx)) {
        const float r = p.size * cr->extent;
        lv_area_t a = {(int32_t)(p.cx - r) - 3, (int32_t)(p.cy - r) - 3, (int32_t)(p.cx + r) + 3, (int32_t)(p.cy + r) + 3};
        if (lv_area_t h; worn_area(idx, p, &h)) add_area(&a, h);  // and what it wears
        return a;
    }
    const bool tight = s_face == ui::Face::Idle && p.level < 0.01f && p.lay < 0.01f && p.think <= 0.001f;
    float r = tight ? (p.size * 0.62f + 2.0f) : (p.size * 0.85f);
    lv_area_t a;
    a.x1 = (int32_t)(p.cx - r) - 2;
    a.x2 = (int32_t)(p.cx + r) + 2;
    a.y1 = (int32_t)(p.cy - r) - 2;
    a.y2 = (int32_t)(p.cy + r) + 2;
    if (is_group(idx)) {
        a.y2 = (int32_t)(p.cy + p.size * 0.62f + 34);
        if (p.lay < 0.5f) {
            a.x1 = std::min(a.x1, (int32_t)p.cx - 152);
            a.x2 = std::max(a.x2, (int32_t)p.cx + 152);
        }
    }
    if (p.think > 0) {
        a.x1 = std::min(a.x1, (int32_t)(p.cx - 40));
        a.x2 = std::max(a.x2, (int32_t)(p.cx + 40));
    }
    if (lv_area_t h; worn_area(idx, p, &h)) add_area(&a, h);  // what it wears
    return a;
}

// The face's body drawn again over it between the lines y0 and y1, turned toward the colour c by opa; a picture, a
// disc of it over it.
void wash_face(lv_layer_t* layer, const Member& m, const Pose& p, float rot, float y0, float y1, uint32_t c, lv_opa_t opa) {
    paint::Painter pp{layer};
    const lv_area_t old = pp.clip(0, y0, W, y1);
    if (pp.mute) {
    } else if (photos::get(m.agent)) {
        pp.disc(p.cx, p.cy, p.size * 0.5f, c, opa);
    } else if (const lv_image_dsc_t* img = shapes::body(m.shape, m.color)) {
        const int n = shapes::IMG_SIZE;
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = img;
        d.scale_x = d.scale_y = (int32_t)(p.size * shapes::span(m.shape) / n * 256.0f + 0.5f);
        if (std::fabs(rot) > 0.3f) d.rotation = (int32_t)(rot * 10.0f);
        d.pivot.x = d.pivot.y = n / 2;
        d.recolor = hex(c);
        d.recolor_opa = opa;
        d.antialias = 1;
        lv_area_t a;
        a.x1 = (int32_t)lroundf(p.cx) - n / 2;
        a.y1 = (int32_t)lroundf(p.cy) - n / 2;
        a.x2 = a.x1 + n - 1;
        a.y2 = a.y1 + n - 1;
        lv_draw_image(layer, &d, &a);
    }
    pp.unclip(old);
}

// An extension greys the face above the line its colour has come back to (ui::FaceFx grey, colour); the
// cable's moment lights it from inside (charge::Fx lit, fill): white, halfway at lit 1, below the line fill of the way up it.
void light_face(lv_layer_t* layer, const Member& m, const Pose& p, float rot) {
    if (p.size < 1) return;
    const float r = p.size * 0.6f;
    const ui::FaceFx al = bot_fx();
    const charge::Fx f = charge::fx();
    const float g = al.grey > 0.01f ? 190 * std::min(1.0f, al.grey) : 0, l = f.lit >= 0.01f ? 127 * std::min(1.0f, f.lit) : 0;
    const float gy = p.cy + r - al.colour * 2 * r, ly = p.cy + r - f.fill * 2 * r;  // grey above gy, light below ly
    // Where both are, one wash of the two mixed: the same body drawn twice over one place shows only the last.
    const float top = g > 0 && l > 0 ? std::min(ly, gy) : gy, bot = g > 0 && l > 0 ? std::max(ly, gy) : gy;
    if (g > 0) wash_face(layer, m, p, rot, 0, top, 0x8A8796, (lv_opa_t)g);
    if (g > 0 && l > 0 && ly < gy) {
        const float w = l / (l + g);
        auto mix = [w](int sh) { const int a = (0x8A8796 >> sh) & 0xFF; return (uint32_t)(a + (255 - a) * w) << sh; };
        wash_face(layer, m, p, rot, top, bot, mix(16) | mix(8) | mix(0), (lv_opa_t)std::max(g, l));
    }
    if (l > 0) wash_face(layer, m, p, rot, g > 0 ? bot : ly, H, 0xFFFFFF, (lv_opa_t)l);
}

// What an extension puts on a page's face (ext::Wear): the face as it is drawn now, for it. False: nothing goes on
// this one (a group, a picture, a face gone to the thinking dots). Its place at rest is the face at its largest
// (idle, its voice swelling it), on the page as it stands or raised over a status line.
bool worn_face(int idx, const Pose& p, ext::WornFace* f) {
    if (idx < 0 || idx >= (int)s_pages.size() || is_group(idx)) return false;
    const Page& pg = s_pages[idx];
    if (pg.members.empty()) return false;
    const Member& m = pg.members.back();
    if (photos::get(m.agent)) return false;
    const ext::PageRenderer* cr = page_renderer(idx);
    if (cr) {
        if (!cr->draw || p.think > 0.001f) return false;
        f->size = p.size, f->rot = 0;
    } else {
        const float k = std::clamp((p.think - 0.4f) / 0.6f, 0.0f, 1.0f);
        if (k >= 0.5f) return false;  // it shrinks with the face, and goes with its eyes
        f->size = p.think <= 0.001f ? p.size : p.size * (1.0f - 0.86f * k);
        f->rot = p.think <= 0.001f ? m.tilt + p.tilt + std::sin(idle_t() * 2 * PI / 5.3f) * 1.8f : 0;
    }
    f->slot = (uint32_t)idx * 2, f->here = idx == s_page;
    f->shape = m.shape, f->color = m.color, f->renderer = cr, f->scene = nullptr;
    f->cx = p.cx, f->cy = p.cy;
    const float cy = idx == s_page ? s_brief_cy : H / 2.0f;
    f->rest_cx = W / 2.0f, f->rest_cy = H / 2.0f, f->raised_cy = BRIEF_CY;
    f->rest_size = (cr ? cr->rest_brief : brief_body(idx, H / 2.0f)) * 1.09f;
    f->raised = std::clamp((H / 2.0f - cy) / (H / 2.0f - BRIEF_CY), 0.0f, 1.0f);
    f->raised_size = f->raised > 0 ? (cr ? cr->rest_brief : brief_body(idx, BRIEF_CY)) * 1.09f : f->rest_size;
    return true;
}
// What it covers on the screen with the face's middle at p.cx, p.cy; false: nothing on this face.
bool worn_area(int idx, const Pose& p, lv_area_t* a) {
    if (!s_wear || !s_wear->area || !worn_look()) return false;
    ext::WornFace f;
    return worn_face(idx, p, &f) && s_wear->area(f, a);
}
void draw_worn(lv_layer_t* layer, int idx, const Pose& p) {
    if (!s_wear || !s_wear->draw || !worn_look()) return;
    ext::WornFace f;
    if (worn_face(idx, p, &f)) s_wear->draw(layer, f);
}

void draw_single(lv_layer_t* layer, const Member& m, const Pose& p, float t, int slot) {
    float rot = m.tilt + p.tilt + std::sin(t * 2 * PI / 5.3f) * 1.8f;
    const bool photo = photos::get(m.agent) != nullptr;
    if (p.think <= 0.001f) {
        if (photo) draw_ring(layer, m.color, p.cx, p.cy, p.size, p.level, t, LV_OPA_COVER);
        draw_body(layer, m, p.cx, p.cy, p.size, rot, LV_OPA_COVER, slot, !photo);
        if (slot == s_page * 2) light_face(layer, m, p, rot);  // under the eyes
        draw_eyes(layer, m, p.cx, p.cy, p.size, rot, p.look_x, p.look_y, p.blink, LV_OPA_COVER);
        if (slot >= 0 && slot % 2 == 0) draw_worn(layer, slot / 2, p);  // over the eyes
        return;
    }
    // Convo "thinking" morph: the body collapses into three pulsing dots.
    const float k = std::clamp((p.think - 0.4f) / 0.6f, 0.0f, 1.0f);
    const lv_color_t col = hex(m.color);
    const float body_size = p.size * (1.0f - 0.86f * k);
    const lv_opa_t body_opa = (lv_opa_t)(255 * (1.0f - k));
    if (body_opa > 4) {
        if (photo) draw_ring(layer, m.color, p.cx, p.cy, body_size, 0, t, body_opa);
        draw_body(layer, m, p.cx, p.cy, body_size, 0, body_opa, slot, !photo);
        if (k < 0.5f) draw_eyes(layer, m, p.cx, p.cy, body_size, 0, 0, 0, 0, (lv_opa_t)(255 * (1.0f - 2 * k)));
        if (slot >= 0 && slot % 2 == 0) draw_worn(layer, slot / 2, p);  // shrinking with it, gone with its eyes
    }
    const float spacing = 20.0f;
    const float base[3] = {5.0f, 7.5f, 5.0f};
    if (p.send >= 0 && k >= 1.0f) {
        // Sending: three outlines that fill left to right as what you said goes up. Once the server has it all,
        // the face turns to Think and they pulse as usual.
        for (int i = 0; i < 3; i++) {
            const float r = base[1];
            const float x = p.cx + (i - 1) * spacing;
            lv_draw_arc_dsc_t d;
            lv_draw_arc_dsc_init(&d);
            d.color = col;
            d.width = 2;
            d.center.x = (int32_t)lroundf(x);
            d.center.y = (int32_t)lroundf(p.cy);
            d.radius = (uint16_t)lroundf(r);
            d.start_angle = 0;
            d.end_angle = 360;
            lv_draw_arc(layer, &d);
            const float f = std::clamp(p.send * 3.0f - i, 0.0f, 1.0f);
            if (f > 0.05f) draw_oval(layer, x, p.cy, 2 * r * f, 2 * r * f, col, LV_OPA_COVER);
        }
        return;
    }
    for (int i = 0; i < 3; i++) {
        float r = base[i];
        if (i != 1) r *= k;  // side dots grow out of nothing
        else r = lerp(body_size * 0.5f, r, k);
        if (k >= 1.0f && !p.think_exit) {
            float ph = p.tsec * 2 * PI * 1.3f - i * 0.9f;
            r *= 1.0f + 0.35f * std::max(0.0f, std::sin(ph));
        }
        if (r < 0.6f) continue;
        lv_opa_t o = (i == 1) ? (lv_opa_t)(255 * k) : (lv_opa_t)LV_OPA_COVER;
        draw_oval(layer, p.cx + (i - 1) * spacing, p.cy, r * 2, r * 2, col, o);
    }
}

// A custom page's agent in the pose the page has now (p: pose_for, in the place it is drawn).
ext::PagePose custom_pose(int idx, const Pose& p) {
    const Page& pg = s_pages[idx];
    const bool active = idx == s_page;
    ext::PagePose q{};
    q.cx = p.cx;
    q.cy = p.cy;
    q.size = p.size;
    uint32_t h = 2166136261u;  // its own blinks and glances, from its id
    for (char ch : pg.id) h = (h ^ (uint8_t)ch) * 16777619u;
    q.seed = h % 997;
    q.face = active ? s_face : ui::Face::Idle;
    q.mic = active ? s_a.mic : 0;
    q.reply = active ? s_a.reply : 0;
    q.send = p.send;
    for (int i = 0; i < 4; i++) q.w[i] = active ? s_a.w[i] : i == 0;
    q.t = s_anim_ms / 1000.0;
    q.still = s_still && q.face == ui::Face::Idle;
    q.slot = idx * 2;
    if (active) {
        const charge::Fx f = charge::fx();
        q.lit = f.lit, q.fill = f.fill;
    }
    return q;
}

void avatar_draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(4);
#endif
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(obj);
    if (idx < 0 || idx >= (int)s_pages.size()) return;
    const Page& pg = s_pages[idx];
    if (pg.members.empty()) return;
    Pose p = pose_for(idx);
    if (idx == s_page && !s_scrolling) {  // the squeeze of a press as this frame draws it (its first strip's)
        static uint32_t frame = 0;
        if (frame != s_frame) frame = s_frame, s_press_drawn = face_press();
    }
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    // The screen is drawn in strips of 20 lines and this runs for each one, for every page in sight: 75 times a
    // frame of a swipe. A strip the face has nothing in (its box is the one a change of it repaints) is done here.
    const lv_area_t box = avatar_bounds(idx, p);
    if (off_strip(layer, box.x1 + c.x1, box.y1 + c.y1, box.x2 + c.x1, box.y2 + c.y1)) return;
    p.cx += c.x1;
    p.cy += c.y1;
    const float t = idle_t();

    if (const ext::PageRenderer* cr = page_renderer(idx); cr && cr->draw) {
        const Member& m = pg.members.back();
        cr->draw(layer, m.shape, m.color, photos::get(m.agent), custom_pose(idx, p), LV_OPA_COVER);
        draw_worn(layer, idx, p);
        return;
    }
    if (pg.members.size() == 1) {
        draw_single(layer, pg.members[0], p, t, idx * 2);
        return;
    }
    // Group: back member up-left with sleepy dash eyes, front member down-right, name below.
    const Member& back = pg.members[0];
    const Member& front = pg.members[1];
    const float bs = p.size * 0.66f, fs = p.size * 0.70f;
    const float bx = p.cx - p.size * 0.17f, by = p.cy - p.size * 0.15f;
    const float fx = p.cx + p.size * 0.12f, fy = p.cy + p.size * 0.12f;
    const float wob = std::sin(t * 2 * PI / 4.1f) * 2.0f;
    if (p.think > 0.001f) {
        draw_single(layer, front, p, t, idx * 2 + 1);
        return;
    }
    draw_body(layer, back, bx, by + wob * 0.5f, bs, back.tilt + 6, LV_OPA_COVER, idx * 2);
    draw_eyes(layer, back, bx + bs * 0.08f, by - bs * 0.02f, bs, 20, 0.04f, -0.10f, 0.72f, LV_OPA_COVER);
    draw_body(layer, front, fx, fy, fs, front.tilt - 4 + wob, LV_OPA_COVER, idx * 2 + 1);
    draw_eyes(layer, front, fx, fy, fs, front.tilt - 4 + wob, p.look_x, p.look_y, p.blink, LV_OPA_COVER);
    // The name gives way to a conversation, and to the dial's buttons.
    const lv_opa_t name_opa =
        (lv_opa_t)(255 * std::clamp(1.0f - p.lay * 2.0f, 0.0f, 1.0f) * std::clamp(1.0f - p.dial * 3.0f, 0.0f, 1.0f));
    if (name_opa > 4 && !pg.name.empty()) {
        lv_draw_label_dsc_t l;
        lv_draw_label_dsc_init(&l);
        l.text = pg.name.c_str();
        l.font = paint::text_font();
        l.color = lv_color_white();
        l.opa = name_opa;
        l.align = LV_TEXT_ALIGN_CENTER;
        lv_area_t a;
        a.x1 = (int32_t)p.cx - 150;
        a.x2 = (int32_t)p.cx + 150;
        a.y1 = (int32_t)(p.cy + p.size * 0.50f);
        a.y2 = a.y1 + lv_font_get_line_height(l.font) + 4;
        lv_draw_label(layer, &l, &a);
    }
}

// -------------------------------------------------------------- waveform ---

void wave_draw_cb(lv_event_t* e) {
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    if (s_page >= (int)s_pages.size()) return;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const float vis = s_a.lay;
    if (vis < 0.02f) return;
    if (const ext::PageRenderer* cr = page_renderer(s_page); cr && cr->draw_wave) {
        cr->draw_wave(layer, c, s_pages[s_page].color, s_face, sending(), vis, s_bars, WAVE_BARS, lv_tick_get());
        return;
    }
    const lv_color_t col = hex(s_pages[s_page].color);
    const int cy = (c.y1 + c.y2) / 2;
    const bool dim = s_face == ui::Face::Think || s_face == ui::Face::Idle;
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = col;
    r.radius = 2;
    for (int i = 0; i < WAVE_BARS; i++) {
        float v = s_bars[i];
        int h = std::max(4, (int)(v * (WAVE_H - 6)));
        h &= ~1;
        float o = dim ? 0.35f : 0.45f + 0.55f * std::min(1.0f, v * 2.5f);
        r.bg_opa = (lv_opa_t)(255 * o * vis);
        lv_area_t a;
        a.x1 = c.x1 + i * BAR_STEP;
        a.x2 = a.x1 + (h <= 4 ? 3 : BAR_W) - 1;
        a.y1 = cy - h / 2;
        a.y2 = cy + h / 2 - 1;
        if (off_strip(layer, a.x1, a.y1, a.x2, a.y2)) continue;
        lv_draw_rect(layer, &r, &a);
    }
}

// ----------------------------------------------------------------- RSVP ---

std::vector<std::string> split_utf8(const std::string& s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        out.push_back(s.substr(i, n));
        i += n;
    }
    return out;
}

bool is_letter(const std::string& g) {
    if (g.size() > 1) return true;  // treat non-ASCII as letters (accents etc.)
    return isalnum((unsigned char)g[0]) != 0;
}

int text_width(const std::string& s) {
    if (s.empty()) return 0;
    lv_point_t sz;
    lv_text_get_size(&sz, s.c_str(), &font_rsvp_38, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

// The anchor letter takes the current bot's colour, lifted toward white if too dark for the pill.
uint32_t orp_color() {
    uint32_t c = s_page < (int)s_pages.size() ? s_pages[s_page].color : ORP_COLOR;
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    const int peak = std::max({r, g, b});
    if (peak < 0x90) {
        const float k = (0x90 - peak) / 144.0f;
        r += (int)((255 - r) * k);
        g += (int)((255 - g) * k);
        b += (int)((255 - b) * k);
    }
    return (uint32_t)(r << 16 | g << 8 | b);
}

void set_word(const std::string& word) {
    if (word.empty()) {
        lv_label_set_text(s_pre, "");
        lv_label_set_text(s_orp, "");
        lv_label_set_text(s_post, "");
        return;
    }
    auto g = split_utf8(word);
    int first = 0, last = (int)g.size() - 1;
    while (first < last && !is_letter(g[first])) first++;
    while (last > first && !is_letter(g[last])) last--;
    const int len = last - first + 1;
    int orp = len <= 1 ? 0 : len <= 5 ? 1 : len <= 9 ? 2 : len <= 13 ? 3 : 4;
    orp = std::min(first + orp, (int)g.size() - 1);
    std::string pre, mid = g[orp], post;
    for (int i = 0; i < orp; i++) pre += g[i];
    for (int i = orp + 1; i < (int)g.size(); i++) post += g[i];
    lv_label_set_text(s_pre, pre.c_str());
    lv_obj_set_style_text_color(s_orp, hex(orp_color()), 0);
    lv_label_set_text(s_orp, mid.c_str());
    lv_label_set_text(s_post, post.c_str());
    // The whole word centred in the pill; the highlighted letter just marks where to look.
    const int wp = text_width(pre), wo = text_width(mid), wq = text_width(post);
    const int x0 = PILL_W / 2 - (wp + wo + wq) / 2;
    lv_obj_align(s_pre, LV_ALIGN_LEFT_MID, x0, -1);
    lv_obj_align(s_orp, LV_ALIGN_LEFT_MID, x0 + wp, -1);
    lv_obj_align(s_post, LV_ALIGN_LEFT_MID, x0 + wp + wo, -1);
}

// ---------------------------------------------------------------- jarvis ---
// Jarvis mode: one HUD ring instead of the avatars, modelled on the J.A.R.V.I.S. ring in the
// reference video. Idle is sky blue; speaking turns it teal and the core swells and glows with the voice.

constexpr int HUD_CX = W / 2;
constexpr int HUD_CY = H / 2;
// Ring and core colours per state, as in the video: idle sky blue, listening cyan, thinking silver,
// speaking teal with a lit core.
struct HudPalette {
    uint32_t ring, core;
};
constexpr HudPalette HUD_PAL[] = {
    {paint::HUD_CYAN, 0x0A1E26},  // Idle
    {0x3FE2EE, 0x0A2329},  // Listen
    {0xD6DCE2, 0x16191C},  // Think
    {0x5CF2C6, 0x1B6E5E},  // Speak
};
constexpr int HUD_TICKS = 120;
constexpr float HUD_TICK_R = 228;  // outer end of the tick ring
constexpr float HUD_SEG_R = 201;   // centre line of the segmented ring
constexpr float HUD_THIN_R = 186;
constexpr float HUD_DOT_R = 176;   // orange dots
constexpr float HUD_ARC_R = 162;   // orange arc
constexpr float HUD_RING_R = 150;  // dotted ring
constexpr float HUD_CORE_R = 66;
constexpr int HUD_ARC_LEN = 100;   // degrees
constexpr int HUD_LABEL_Y = 332;   // state word ("LISTENING") between the core and the dotted ring
constexpr int HUD_ARC_A0 = 205;    // the orange arc stays put (upper left), as decoration
constexpr int HUD_FRAME_MS = 66;   // the core follows the voice at about 15 fps
constexpr int HUD_CHASE_MS = 140;  // thinking: the next outer segment lights up
constexpr const char* HUD_STATE[] = {"ONLINE", "LISTENING", "THINKING", "SPEAKING"};
// The segmented ring as measured from the video: {start, end} in degrees, 0 = 3 o'clock, clockwise.
constexpr int HUD_SEGS[][2] = {{192, 226}, {240, 273}, {292, 325}, {344, 377}, {30, 70}, {87, 120}, {140, 173}};
constexpr const char* HUD_TITLE = "J.A.R.V.I.S.";
// As the quick panel's dial (shade.cpp): the tick band at this much of itself, and this many degrees of it at the
// bottom left to the levels' names.
constexpr float HUD_DIAL_TICKS = 0.47f, HUD_DIAL_GAP = 56;

// Kept cheap for the puck: nothing moves in standby; listening and speaking only resize the core with the voice;
// thinking lights the outer segments one after another. Each change repaints only what it touches, and a state
// change switches colours at once (one full repaint, no fade).
struct HudState {
    float level = 0;     // smoothed audio level (your voice while listening, the bot's while speaking)
    int chase = -1;      // thinking: the lit segment
    uint32_t frame_at = 0, chase_at = 0;
    float drawn_core = 0;
    int drawn_face = -1, drawn_wifi = -1, drawn_levels = -1;
    bool drawn_status = false, drawn_call = false;
    int drawn_send = -1;  // sending: outer segments lit (-1: not sending)
};

bool s_call_open = false;  // a voice call is open (the idle label says ONLINE, else READY)
bool s_call_on = false;  // the call's buttons show
bool s_mic_off = false;  // the microphone is off, in a conversation or not (ui::set_call_buttons)
bool s_call_badge = false;  // no pill (the setting): the mic-off badge shows instead, in a call while muted
// ui::set_call_buttons as told: a conversation is on, and the setting wants the pill.
bool s_call_live = false, s_call_pill = true;
HudState s_h;

lv_obj_t* active_hud_obj() {
    const Page* p = active_page();
    return p && p->scene == ui::Scene::Jarvis ? p->av : nullptr;
}

// -------------------------------------------------------------------------------- custom scene ---
// A screen a provider draws itself (ui::CustomScene): a full-screen tile canvas whose drawing and timer
// go to the page's scene. Everything on top of it stays ui's.
lv_timer_t* s_custom_timer = nullptr;
struct PrimedCustom {
    const ui::CustomScene* scene = nullptr;
    lv_obj_t* obj = nullptr;
};
std::vector<PrimedCustom> s_primed_customs;

// Where the scene being drawn says its face is (ui::avatar_at), for what an extension puts on it (ext::Wear); and
// the face its area was last redrawn for.
struct SceneFace {
    float cx = 0, cy = 0, r = 0;
};
SceneFace s_face_now, s_face_worn;
bool s_face_worn_on = false;
// A scene's face for the extension: round, at rest where the scene says its avatar is, as big as it says it gets.
ext::WornFace scene_face(int idx, lv_obj_t* obj, const SceneFace& sf) {
    const ui::CustomScene* c = s_pages[idx].custom;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    ext::WornFace f;
    f.slot = 0x10000u + (uint32_t)idx, f.here = idx == s_page, f.scene = c, f.color = c->accent;
    f.cx = sf.cx, f.cy = sf.cy, f.size = 2 * sf.r;
    f.rest_cx = (float)(c->avatar_x + a.x1), f.rest_cy = (float)(c->avatar_y + a.y1), f.rest_size = 2.0f * c->face_r;
    return f;
}
void custom_draw_cb(lv_event_t* e) {
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    const int idx = (int)(intptr_t)lv_obj_get_user_data(obj);
    if (idx < 0 || idx >= (int)s_pages.size()) return;
    const ui::CustomScene* c = s_pages[idx].custom;
    s_face_now = {};
    if (c && c->draw) c->draw(e);
    // What an extension puts on the face, where the scene drew it now (in a call too).
    if (c && s_face_now.r > 0 && s_wear && s_wear->draw && worn_look())
        s_wear->draw(lv_event_get_layer(e), scene_face(idx, obj, s_face_now));
}
void custom_cover_cb(lv_event_t* e) {
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    const int idx = (int)(intptr_t)lv_obj_get_user_data(obj);
    if (idx < 0 || idx >= (int)s_pages.size()) return;
    const ui::CustomScene* c = s_pages[idx].custom;
    if (c && c->cover) c->cover(e);
}
// What the custom scene is told at each of its frames (ui.h SceneView).
ui::SceneView scene_view() {
    ui::SceneView v{};
    v.face = s_face;
    v.sending = sending();
    v.hint = s_want_status && !s_call_on;  // the call's buttons have its place (apply_visibility)
    v.buttons = s_call_on;
    v.now_ms = lv_tick_get();
    v.levels = &status::levels();
    v.panel = shade::disc();
    v.moving = shade::moving() || press_moving();
    v.pulse = tap_pulse();
    v.press = face_press();
    const charge::Fx f = charge::fx();
    v.jolt_x = f.dx, v.jolt_y = f.dy, v.jolt_grow = f.grow, v.lit = f.lit, v.fill = f.fill;
    v.moving = v.moving || charge::moving();
    return v;
}
ui::SceneView idle_scene_view() {
    ui::SceneView v{};
    v.fill = 1;
    v.face = ui::Face::Idle;
    v.now_ms = lv_tick_get();
    v.levels = &status::levels();
    return v;
}
void prime_custom(int idx, lv_obj_t* target = nullptr) {
    if (idx < 0 || idx >= (int)s_pages.size()) return;
    const Page& pg = s_pages[idx];
    if (pg.scene != ui::Scene::Custom || !pg.custom || !pg.custom->tick) return;
    lv_obj_t* obj = target ? target : pg.av;
    if (!obj) return;
    for (auto& pc : s_primed_customs) {
        if (pc.scene == pg.custom) {
            pc.obj = obj;
            return;
        }
    }
    s_primed_customs.push_back({pg.custom, obj});
    pg.custom->tick(obj, idx == s_page ? scene_view() : idle_scene_view());
}
void tick_primed_neighbors() {
    const ui::CustomScene* active = cur_custom();
    const ui::SceneView idle = idle_scene_view();
    for (const auto& pc : s_primed_customs) {
        if (pc.scene && pc.scene != active && pc.scene->tick && pc.obj) pc.scene->tick(pc.obj, idle);
    }
}
void leave_unused_customs(const ui::CustomScene* keep) {
    lv_obj_t* keep_obj = nullptr;
    for (const auto& pc : s_primed_customs) {
        if (pc.scene == keep) {
            keep_obj = pc.obj;
        } else if (pc.scene && pc.scene->leave) {
            pc.scene->leave();
        }
    }
    s_primed_customs.clear();
    if (keep && keep_obj) s_primed_customs.push_back({keep, keep_obj});
}
void sync_custom_timer() {
    const ui::CustomScene* c = cur_custom();
    if (!c) return;
    if (!s_custom_timer) {
        s_custom_timer = lv_timer_create([](lv_timer_t*) {
            if (s_scrolling) return;
            const Page* pg = active_page();
            if (!pg || pg->scene != ui::Scene::Custom || !pg->custom || !pg->custom->tick || !pg->av) return;
            pg->custom->tick(pg->av, scene_view());
            // What an extension put on the face follows it: the scene redraws only its face, so where that was and
            // will be is redrawn too when the face moved (or it came or went).
            const bool on = s_wear && s_wear->area && worn_look();
            const SceneFace a = s_face_worn, b = s_face_now;
            if (on != s_face_worn_on) {
                s_face_worn_on = on, s_face_worn = b;
                lv_obj_invalidate(pg->av);
            } else if (on && b.r > 0 && (std::fabs(a.cx - b.cx) >= 0.5f || std::fabs(a.cy - b.cy) >= 0.5f || std::fabs(a.r - b.r) >= 0.5f)) {
                lv_area_t x, y;
                if (a.r > 0 && s_wear->area(scene_face(s_page, pg->av, a), &x)) lv_obj_invalidate_area(pg->av, &x);
                if (s_wear->area(scene_face(s_page, pg->av, b), &y)) lv_obj_invalidate_area(pg->av, &y);
                s_face_worn = b;
            }
        }, c->frame_ms, nullptr);
    } else {
        lv_timer_set_period(s_custom_timer, c->frame_ms);
    }
}

lv_color_t hud_color(ui::Face f = s_face) { return hex(HUD_PAL[(int)f].ring); }

// The core grows a little with the voice: more for the bot's voice than for yours.
float core_radius(bool active = true) {
    if (!active) return HUD_CORE_R;
    return HUD_CORE_R * (1.0f + s_h.level * (s_face == ui::Face::Speak ? 0.07f : 0.04f) + PULSE_GROW * tap_pulse()) *
           (1.0f - ui::PRESS_SQUEEZE * face_press()) * (1.0f + charge::fx().grow);
}

// An arc centred on radius r (LVGL's radius is the outer edge). Angles: 0 = 3 o'clock, clockwise.
void hud_arc(lv_layer_t* layer, int cx, int cy, float r, int w, int a0, int a1, lv_color_t c, lv_opa_t opa,
             bool rounded = false) {
    if (opa < 3 || w < 1) return;
    if (const float R = r + w / 2.0f + 1; off_strip(layer, cx - R, cy - R, cx + R, cy + R)) return;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = c;
    d.opa = opa;
    d.width = w;
    d.center.x = cx;
    d.center.y = cy;
    d.radius = (uint16_t)lroundf(r + w / 2.0f);
    const bool full = a1 - a0 >= 360;
    a0 = ((a0 % 360) + 360) % 360;
    a1 = ((a1 % 360) + 360) % 360;
    d.start_angle = full ? 0 : a0;
    d.end_angle = full ? 360 : a1;
    d.rounded = rounded;
    if (full) {
        lv_draw_arc(layer, &d);
        return;
    }
    // A part of a circle is drawn inside its own box only: LVGL works an arc out across the whole circle's width,
    // row by row, so the HUD's seven segments and its orange arc took 85 ms of a 190 ms frame on the puck.
    lv_area_t box, both;
    lv_draw_arc_get_area(cx, cy, d.radius, d.start_angle, d.end_angle, d.width, d.rounded, &box);
    lv_area_increase(&box, 2, 2);
    const lv_area_t strip = layer->_clip_area;
    if (!lv_area_intersect(&both, &strip, &box)) return;
    layer->_clip_area = both;
    lv_draw_arc(layer, &d);
    layer->_clip_area = strip;
}

// The directions the HUD's ticks and dots lie in, worked out once: the draw callback runs for every strip of the
// screen, about 47 times a frame.
struct HudDir {
    float s, k;  // sine and cosine
};
const HudDir* hud_dirs(int n) {
    // Three rings: the ticks (HUD_TICKS, from 0), the dotted ring (48, every 7.5), the orange dots (5 from 294, by 20).
    static HudDir ticks[HUD_TICKS], ring[48], dots[5];
    static bool made = false;
    if (!made) {
        made = true;
        for (int i = 0; i < HUD_TICKS; i++) {
            const float a = i * 360.0f / HUD_TICKS * PI / 180.0f;
            ticks[i] = {std::sin(a), std::cos(a)};
        }
        for (int i = 0; i < 48; i++) ring[i] = {std::sin(i * 7.5f * PI / 180.0f), std::cos(i * 7.5f * PI / 180.0f)};
        for (int i = 0; i < 5; i++) {
            const float a = (294 + i * 20) * PI / 180.0f;
            dots[i] = {std::sin(a), std::cos(a)};
        }
    }
    return n == HUD_TICKS ? ticks : n == 48 ? ring : dots;
}

void hud_line(lv_layer_t* layer, int cx, int cy, float r0, float r1, const HudDir& dir, int w, lv_color_t c,
              lv_opa_t opa) {
    const float x0 = cx + dir.k * r0, y0 = cy + dir.s * r0, x1 = cx + dir.k * r1, y1 = cy + dir.s * r1;
    if (off_strip(layer, std::min(x0, x1) - w, std::min(y0, y1) - w, std::max(x0, x1) + w, std::max(y0, y1) + w)) return;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.opa = opa;
    d.width = w;
    d.p1.x = (lv_value_precise_t)lroundf(x0);
    d.p1.y = (lv_value_precise_t)lroundf(y0);
    d.p2.x = (lv_value_precise_t)lroundf(x1);
    d.p2.y = (lv_value_precise_t)lroundf(y1);
    lv_draw_line(layer, &d);
}

// Wi-Fi as the HUD says it: 0 fine, 1 weak, 2 connecting, 3 lost.
int hud_wifi() {
    switch (status::levels().wifi) {
        case ui::Wifi::Lost: return 3;
        case ui::Wifi::Connecting: return 2;
        case ui::Wifi::Weak: return 1;
        default: return 0;
    }
}

// The word under the core: the state, or the Wi-Fi problem when there is one.
const char* hud_label(uint32_t* color) {
    *color = HUD_PAL[(int)s_face].ring;
    switch (hud_wifi()) {
        case 3: *color = 0xFF453A; return "NO WIFI";
        case 2: *color = 0xFFFFFF; return "CONNECTING";
        case 1: if (s_face == ui::Face::Idle) { *color = 0xFFB020; return "WEAK WIFI"; } break;
    }
    if (sending()) return "SENDING";
    return s_face == ui::Face::Idle && !s_call_open ? "READY" : HUD_STATE[(int)s_face];
}

// A hint or error ("Connecting to Wi-Fi…") takes the state word's place, in its lettering and colour: capitals,
// on one or two lines that stay inside the dotted ring. One too long for that drops to the small HUD size.
struct HudType {
    const lv_font_t* font;
    int letter_space, cap, pitch, lines;  // cap: glyph height (from the top of the line box); pitch: line to line
};
const HudType HUD_TYPES[] = {{&font_hud_24, 2, 18, 26, 2}, {&font_hud_14, 1, 10, 17, 3}};
constexpr float HUD_TEXT_R = 144;     // text stays inside the dots of the dotted ring (r 150)
constexpr int HUD_STATUS_TOP = 311;   // just under the core's halo
constexpr int HUD_LABEL_MID = HUD_LABEL_Y - 6;  // middle of the state word's capitals

// The HUD fonts have capitals, digits, space and % ' - . ? only.
std::string hud_text(const std::string& s) {
    std::string up;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        if (s.compare(i, 3, "\xE2\x80\xA6") == 0) {  // ellipsis
            up += "...";
            i += 3;
        } else if (s.compare(i, 3, "\xE2\x80\x99") == 0) {  // the typographic apostrophe, as the font's
            up += '\'';
            i += 3;
        } else if (c == '\n') {  // the HUD wraps its own lines: a break ends a sentence ("... CALL. TAP TO RETRY")
            if (!up.empty() && up.back() != '.' && up.back() != '?') up += '.';
            up += ' ';
            i++;
        } else if (c >= 0x80) {  // not in the font
            up += ' ';
            for (i++; i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; i++) {}
        } else {
            up += (char)toupper(c);
            i++;
        }
    }
    for (size_t p; (p = up.find("WI-FI")) != std::string::npos;) up.replace(p, 5, "WIFI");  // as in NO WIFI
    std::string out;
    for (char c : up) {
        if (!(isupper((unsigned char)c) || isdigit((unsigned char)c) || (c && strchr("%'-.?", c)))) c = ' ';
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

int hud_text_width(const std::string& s, const HudType& t) {
    lv_point_t sz;
    lv_text_get_size(&sz, s.c_str(), t.font, t.letter_space, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

// Width a line of text can take with its capitals from y top to top + cap, inside HUD_TEXT_R.
float hud_room(int top, int cap) {
    const float d = std::max(std::fabs((float)(top - HUD_CY)), std::fabs((float)(top + cap - HUD_CY)));
    return d >= HUD_TEXT_R ? 0 : 2 * std::sqrt(HUD_TEXT_R * HUD_TEXT_R - d * d);
}

int hud_status_top(const HudType& t, int n) {
    return std::max(HUD_STATUS_TOP, HUD_LABEL_MID - ((n - 1) * t.pitch + t.cap) / 2);
}

// Words on at most n lines of type t, broken so the widest line is as short as possible (even lines, no lone last
// word); false if they don't fit.
bool hud_fit(const std::vector<std::string>& words, const HudType& t, int n, std::vector<std::string>* out) {
    const int top = hud_status_top(t, n);
    int best = INT_MAX;
    std::vector<std::string> cur;
    std::function<void(size_t, int)> go = [&](size_t from, int widest) {
        if (from == words.size()) {
            if (widest < best) {
                best = widest;
                *out = cur;
            }
            return;
        }
        if ((int)cur.size() >= n) return;
        const float room = hud_room(top + (int)cur.size() * t.pitch, t.cap);
        std::string line;
        for (size_t k = from; k < words.size(); k++) {
            line += (k > from ? " " : "") + words[k];
            const int w = hud_text_width(line, t);
            if (w > room) break;
            cur.push_back(line);
            go(k + 1, std::max(widest, w));
            cur.pop_back();
        }
    };
    go(0, 0);
    return best != INT_MAX;
}

// Words on at most n lines of type t, each line as full as it gets; false (with what fitted) if they don't fit.
bool hud_wrap(const std::vector<std::string>& words, const HudType& t, int n, std::vector<std::string>* out) {
    out->assign(1, "");
    const int top = hud_status_top(t, n);
    for (const std::string& w : words) {
        std::string& line = out->back();
        const float room = hud_room(top + ((int)out->size() - 1) * t.pitch, t.cap);
        const std::string next = line.empty() ? w : line + " " + w;
        if (hud_text_width(next, t) <= room) {
            line = next;
            continue;
        }
        if (line.empty() || (int)out->size() >= n) return false;
        out->push_back(w);
        if (hud_text_width(w, t) > hud_room(top + ((int)out->size() - 1) * t.pitch, t.cap)) return false;
    }
    return true;
}

struct HudStatus {
    std::string text;  // the status as set (layout cache key)
    const HudType* type = nullptr;
    int top = 0;
    std::vector<std::string> lines;
};
HudStatus s_hud_status;

const HudStatus& hud_status(const char* text) {
    HudStatus& st = s_hud_status;
    if (st.type && st.text == text) return st;
    st.text = text;
    std::vector<std::string> words;
    {
        const std::string t = hud_text(text);
        for (size_t a = 0; a < t.size();) {
            size_t b = t.find(' ', a);
            if (b == std::string::npos) b = t.size();
            words.push_back(t.substr(a, b - a));
            a = b + 1;
        }
    }
    for (const HudType& t : HUD_TYPES)
        for (int n = 1; n <= t.lines; n++)
            if (hud_fit(words, t, n, &st.lines)) {
                st.type = &t;
                st.top = hud_status_top(t, n);
                return st;
            }
    // Too long even small: what fits, ending in "...".
    const HudType& t = HUD_TYPES[sizeof(HUD_TYPES) / sizeof(HUD_TYPES[0]) - 1];
    hud_wrap(words, t, t.lines, &st.lines);
    st.type = &t;
    st.top = hud_status_top(t, t.lines);
    std::string& last = st.lines.back();
    const float room = hud_room(st.top + ((int)st.lines.size() - 1) * t.pitch, t.cap);
    while (!last.empty() && hud_text_width(last + "...", t) > room) last.pop_back();
    last += "...";
    return st;
}

// The levels in the HUD's own parts: the outer segments are the battery (lit by its level, green while charging,
// red when low; thinking and sending keep them for their own use), the orange arc's length is the Wi-Fi signal over
// a dim track of its full length, and a second line under the state word says CHARGING or LOW POWER, or the percent
// for a moment after a wake. Without a battery, or without a Wi-Fi link of its own, those parts are decoration.
// With the microphone off that line says MIC OFF, in the amber the microphone off has everywhere: it matters more
// than the battery's, which the segments still show.
constexpr int HUD_NSEG = sizeof(HUD_SEGS) / sizeof(HUD_SEGS[0]);
constexpr uint32_t HUD_GREEN = paint::GREEN, HUD_RED = paint::RED;
struct HudLevels {
    int lit = HUD_NSEG;    // the first segments lit, clockwise from 9 o'clock; the others dim
    uint32_t lit_col = 0;  // 0: the state's colour
    int arc = HUD_ARC_LEN;
    bool track = false;
    const char* line = nullptr;  // under the state word
    uint32_t line_col = 0;
    int key = 0;  // all of the above in one number: a change repaints the HUD
};

HudLevels hud_levels() {
    static char pwr[16];
    const ui::Levels& lv = status::levels();
    HudLevels h;
    int line = 0;
    if (lv.battery >= 0) {
        h.lit = std::clamp((int)std::lround(lv.battery * HUD_NSEG / 100.0f), 1, HUD_NSEG);
        h.lit_col = lv.charging ? HUD_GREEN : status::battery_low() ? HUD_RED : 0;
        if (lv.charging) h.line = "CHARGING", h.line_col = HUD_GREEN, line = 1;
        else if (status::battery_low()) h.line = "LOW POWER", h.line_col = HUD_RED, line = 2;
        else if (status::glance()) {
            snprintf(pwr, sizeof(pwr), "PWR %d%%", std::clamp(lv.battery, 0, 100));
            h.line = pwr, h.line_col = 0xFFFFFF, line = 3;
        }
    }
    if (s_mic_off) h.line = "MIC OFF", h.line_col = paint::AMBER, line = 4;
    if (lv.wifi != ui::Wifi::None) {
        h.track = true;
        h.arc = lv.wifi == ui::Wifi::Good   ? HUD_ARC_LEN
                : lv.wifi == ui::Wifi::Fair ? HUD_ARC_LEN * 2 / 3
                : lv.wifi == ui::Wifi::Weak ? HUD_ARC_LEN / 3
                                            : 0;
    }
    const int lit_col = h.lit_col == HUD_GREEN ? 1 : h.lit_col ? 2 : 0;
    h.key = ((((h.lit * 4 + lit_col) * 128 + h.arc) * 2 + h.track) * 8 + line) * 128 + (line == 3 ? lv.battery : 0);
    return h;
}

void hud_draw_cb(lv_event_t* e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(0);
#endif
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    const int idx = (int)(intptr_t)lv_obj_get_user_data(obj);
    const bool is_cur = idx == s_page;
    lv_area_t tc;
    lv_obj_get_coords(obj, &tc);
    const int ox = tc.x1, oy = tc.y1;
    const int cx = ox + HUD_CX, cy = oy + HUD_CY;
    const ui::Face face = is_cur ? s_face : ui::Face::Idle;
    const bool send = is_cur && sending();
    const lv_color_t col = hud_color(face);
    const lv_color_t orange = hex(paint::HUD_ORANGE);
    const bool active = face != ui::Face::Idle;
    // Under the quick panel the HUD is its dial: the tick band stays, dimmer; the core shrinks to the dial's middle;
    // the rest of it goes ahead of the levels, which the panel draws where the segments were.
    const float dial = is_cur ? shade::disc() : 0.0f, rest = 1 - paint::seg(dial, 0, 0.35f);
    auto faded = [rest](float opa) { return (lv_opa_t)(opa * rest); };

    // Tick ring: fine ticks, every fifth one longer, a few extra-long ones like the video.
    const HudDir* tick_dir = hud_dirs(HUD_TICKS);
    for (int i = 0; i < HUD_TICKS; i++) {
        const bool major = i % 5 == 0;
        const bool tall = i % 23 == 7;
        const float len = tall ? 22.0f : major ? 16.0f : 11.0f;
        const float deg = i * 360.0f / HUD_TICKS;
        const float keep = std::fabs(deg - 90) < HUD_DIAL_GAP / 2 ? rest : paint::lerp(1.0f, HUD_DIAL_TICKS, dial);
        hud_line(layer, cx, cy, HUD_TICK_R - len, HUD_TICK_R, tick_dir[i], 2, col,
                 (lv_opa_t)((major || tall ? 230 : 150) * keep));
    }
    // Segmented ring. Thinking: one segment lit at a time, the rest dimmed. Sending: the segments light up one by
    // one, clockwise from the top left, as what you said goes up.
    // Otherwise the battery (hud_levels).
    const HudLevels lvl = hud_levels();
    for (int i = 0; i < HUD_NSEG && rest > 0; i++) {
        const auto& sg = HUD_SEGS[i];
        const bool chase = face == ui::Face::Think || send;
        const bool lit = send ? i < s_h.drawn_send : chase && i == s_h.chase;
        if (lit) hud_arc(layer, cx, cy, HUD_SEG_R, 14, sg[0], sg[1], col, faded(60));
        lv_opa_t opa = chase && !lit ? (lv_opa_t)70 : (lv_opa_t)LV_OPA_COVER;
        lv_color_t c = col;
        if (!chase && i >= lvl.lit) opa = 95;
        else if (!chase && lvl.lit_col) c = hex(lvl.lit_col);
        hud_arc(layer, cx, cy, HUD_SEG_R, 6, sg[0], sg[1], c, faded(opa));
    }
    hud_arc(layer, cx, cy, HUD_THIN_R, 2, 0, 360, col, faded(LV_OPA_20));
    // Orange dots on the right: decoration. The orange arc: the Wi-Fi signal (hud_levels).
    const HudDir* dot_dir = hud_dirs(5);
    for (int i = 0; i < 5 && rest > 0; i++)
        draw_oval(layer, cx + dot_dir[i].k * HUD_DOT_R, cy + dot_dir[i].s * HUD_DOT_R, 5, 5, orange, faded(230));
    if (lvl.track) hud_arc(layer, cx, cy, HUD_ARC_R, 6, HUD_ARC_A0, HUD_ARC_A0 + HUD_ARC_LEN, orange, faded(95), true);
    if (lvl.arc > 0) hud_arc(layer, cx, cy, HUD_ARC_R, 6, HUD_ARC_A0, HUD_ARC_A0 + lvl.arc, orange, faded(255), true);
    // Dotted ring.
    const HudDir* ring_dir = hud_dirs(48);
    for (int i = 0; i < 48 && rest > 0; i++)
        draw_oval(layer, cx + ring_dir[i].k * HUD_RING_R, cy + ring_dir[i].s * HUD_RING_R, 3, 3, col,
                  faded(active ? 180 : 110));
    // Core: a soft halo, the disc, an inner glow that brightens with the voice, a bright rim.
    const float h_level = is_cur ? s_h.level : 0.0f;
    const float cr = paint::lerp(core_radius(is_cur), W * ui::DISC_DIAL / 2, dial);
    const float glow = (active ? 0.5f : 0.2f) + 0.5f * h_level;
    hud_arc(layer, cx, cy, cr + 3, 4, 0, 360, col, (lv_opa_t)(70 * glow));
    hud_arc(layer, cx, cy, cr + 7, 4, 0, 360, col, (lv_opa_t)(35 * glow));
    draw_oval(layer, cx, cy, cr * 2, cr * 2, hex(HUD_PAL[(int)face].core), LV_OPA_COVER);
    draw_oval(layer, cx, cy, cr * 1.6f, cr * 1.6f, col,
              (lv_opa_t)std::clamp(14.0f + 30.0f * active + 90.0f * h_level, 0.0f, 255.0f));
    hud_arc(layer, cx, cy, cr, 3, 0, 360, col, (lv_opa_t)(active ? 255 : 150));
    if (is_cur) {  // the cable's moment lights it from inside
        const charge::Fx f = charge::fx();
        ui::charge_light(layer, cx, cy, cr, f.lit, f.fill);
    }

    if (rest <= 0) return;  // the dial's: only the band and the core are the HUD's

    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.text = HUD_TITLE;
    l.opa = faded(255);
    l.font = &font_hud_24;
    l.letter_space = 7;
    l.align = LV_TEXT_ALIGN_CENTER;
    l.color = lv_color_white();
    lv_area_t ta;
    ta.x1 = cx - 150;
    ta.x2 = cx + 150;
    ta.y1 = cy - 15;
    ta.y2 = ta.y1 + 30;
    if (!off_strip(layer, ta.x1, ta.y1, ta.x2, ta.y2)) lv_draw_label(layer, &l, &ta);

    // The handle of the swipe down: a marker at 12 o'clock, the one place on the bezel where a tick points inward. A
    // bar over an arrow, as big as a fingertip: a tap on it opens the panel too.
    {
        paint::Painter p{layer};
        p.alpha = rest;
        p.rect(cx - 26, oy, 52, 44, 0, 0x000000);
        p.rect(cx - 20, oy + 10, 40, 5, 2, HUD_PAL[0].ring);
        p.tri(cx - 20, oy + 20, cx + 20, oy + 20, cx, oy + 38, HUD_PAL[0].ring);
    }

    // A hint or error in the state word's place and colour (the status label itself stays hidden).
    if (is_cur && s_want_status) {
        const HudStatus& st = hud_status(status_words());
        for (size_t i = 0; i < st.lines.size(); i++) {
            lv_draw_label_dsc_t hl;
            lv_draw_label_dsc_init(&hl);
            hl.text = st.lines[i].c_str();
            hl.text_local = 1;
            hl.opa = faded(255);
            hl.font = st.type->font;
            hl.letter_space = st.type->letter_space;
            hl.align = LV_TEXT_ALIGN_CENTER;
            hl.color = col;
            lv_area_t a;
            a.x1 = cx - (int)HUD_TEXT_R;
            a.x2 = cx + (int)HUD_TEXT_R;
            a.y1 = oy + st.top + (int)i * st.type->pitch;
            a.y2 = a.y1 + lv_font_get_line_height(st.type->font);
            if (!off_strip(layer, a.x1, a.y1, a.x2, a.y2)) lv_draw_label(layer, &hl, &a);
        }
        return;
    }

    // State word under the core, and the levels' line under it, placed as a hint's one or two lines.
    uint32_t lc = HUD_PAL[(int)face].ring;
    const char* label = is_cur ? hud_label(&lc) : "READY";
    if (!is_cur) {
        switch (hud_wifi()) {
            case 3: lc = 0xFF453A; label = "NO WIFI"; break;
            case 2: lc = 0xFFFFFF; label = "CONNECTING"; break;
            case 1: lc = 0xFFB020; label = "WEAK WIFI"; break;
            default: break;
        }
    }
    const HudType& t = HUD_TYPES[0];
    const int top = oy + hud_status_top(t, lvl.line ? 2 : 1);
    auto word = [&](const char* text, uint32_t c, int y) {
        lv_draw_label_dsc_t sl;
        lv_draw_label_dsc_init(&sl);
        sl.text = text;
        sl.opa = faded(255);
        sl.font = t.font;
        sl.letter_space = t.letter_space;
        sl.align = LV_TEXT_ALIGN_CENTER;
        sl.color = hex(c);
        lv_area_t la;
        la.x1 = cx - (int)HUD_TEXT_R;
        la.x2 = cx + (int)HUD_TEXT_R;
        la.y1 = y;
        la.y2 = y + lv_font_get_line_height(t.font);
        if (!off_strip(layer, la.x1, la.y1, la.x2, la.y2)) lv_draw_label(layer, &sl, &la);
    };
    word(label, lc, top);
    if (lvl.line) word(lvl.line, lvl.line_col, top + t.pitch);
}

void hud_invalidate_box(float cx, float cy, float r) {
    lv_obj_t* hud = active_hud_obj();
    if (!hud) return;
    lv_area_t c;
    lv_obj_get_coords(hud, &c);
    lv_area_t a;
    a.x1 = c.x1 + (int32_t)(cx - r);
    a.y1 = c.y1 + (int32_t)(cy - r);
    a.x2 = c.x1 + (int32_t)(cx + r) + 1;
    a.y2 = c.y1 + (int32_t)(cy + r) + 1;
    lv_obj_invalidate_area(hud, &a);
}

void hud_invalidate_seg(int i) {
    if (i < 0) return;
    lv_obj_t* hud = active_hud_obj();
    if (!hud) return;
    lv_area_t c;
    lv_obj_get_coords(hud, &c);
    lv_area_t a;
    lv_draw_arc_get_area(c.x1 + HUD_CX, c.y1 + HUD_CY, (uint16_t)(HUD_SEG_R + 7), HUD_SEGS[i][0] % 360,
                         HUD_SEGS[i][1] % 360, 14, false, &a);
    lv_area_increase(&a, 3, 3);
    lv_obj_invalidate_area(hud, &a);
}

void hud_tick() {
    lv_obj_t* hud = active_hud_obj();
    if (!hud) return;
    const uint32_t now = lv_tick_get();
    // A new state, hint, Wi-Fi state, levels or call state: one full repaint.
    const int send_segs = sending() ? (int)std::ceil(s_send * HUD_NSEG - 0.001f) : -1;
    const int levels = hud_levels().key;
    if ((int)s_face != s_h.drawn_face || s_want_status != s_h.drawn_status || hud_wifi() != s_h.drawn_wifi ||
        s_call_open != s_h.drawn_call || send_segs != s_h.drawn_send || levels != s_h.drawn_levels) {
        s_h.drawn_send = send_segs;
        s_h.drawn_face = (int)s_face;
        s_h.drawn_status = s_want_status;
        s_h.drawn_wifi = hud_wifi();
        s_h.drawn_levels = levels;
        s_h.drawn_call = s_call_open;
        s_h.chase = s_face == ui::Face::Think ? 0 : -1;
        s_h.chase_at = now;
        if (s_face != ui::Face::Listen && s_face != ui::Face::Speak) s_h.level = 0;
        s_h.drawn_core = core_radius();
        lv_obj_invalidate(hud);
        return;
    }
    if (charge::moving()) {  // the cable's moment shakes the core: what it covers, now and a frame ago
        const float cr = core_radius();
        hud_invalidate_box(HUD_CX, HUD_CY, std::max(cr, s_h.drawn_core) + 13);
        s_h.drawn_core = cr;
    }
    if (s_face == ui::Face::Think) {
        if (now - s_h.chase_at >= (uint32_t)HUD_CHASE_MS) {
            s_h.chase_at = now;
            hud_invalidate_seg(s_h.chase);
            s_h.chase = (s_h.chase + 1) % HUD_NSEG;
            hud_invalidate_seg(s_h.chase);
        }
        return;
    }
    if (s_face != ui::Face::Listen && s_face != ui::Face::Speak) return;  // standby / online: nothing moves
    if (sending()) return;  // the core holds still while what you said goes up
    if (now - s_h.frame_at < (uint32_t)HUD_FRAME_MS) return;
    s_h.frame_at = now;
    const float lvl = s_face == ui::Face::Listen ? std::min(1.0f, audio::mic_level() * 1.6f)
                                                 : std::min(1.0f, audio::out_level() * 1.4f);
    const float before = s_h.level;
    s_h.level = approach(s_h.level, lvl, lvl > s_h.level ? 0.6f : 0.3f);
    if (s_h.level < 0.01f) s_h.level = 0;
    const float cr = core_radius();
    const bool pulsed = std::fabs(cr - s_h.drawn_core) >= 1;  // a tap's pulse, or its end
    if (!pulsed && std::fabs(s_h.level - before) < 0.02f && s_h.level != 0) return;  // too small to see
    if (!pulsed && s_h.level == before) return;
    hud_invalidate_box(HUD_CX, HUD_CY, std::max(cr, s_h.drawn_core) + 13);
    s_h.drawn_core = cr;
}

// ------------------------------------------------------------ call buttons ---
// While a conversation is on (ui::set_call_buttons): one pill at the bottom, Mute on its left half and Hang up on its
// right, CALL_GAP apart. Each half is drawn 102 x 76 px (about 8 x 6 mm), small for a fingertip low on a round
// screen. Mute, which a wrong touch only turns on or off, takes a tap on all of the screen's left half under CALL_TOP
// (10 px above the pill). Hang up ends the call, so it is where it is painted: its half and HANG_PAD round it (as
// far up as CALL_TOP), and the rest of the lower right does nothing. That place is the call's while it is on (ui.h
// CALL_TOP): the two objects take every touch there, so none reaches the home screen under them; a finger that slides
// away (a swipe) presses neither. The pill is live CALL_LIVE_MS after it shows: a second tap low on the screen, right
// after the one that began the conversation, neither mutes nor ends it. The top (BOOT) button does the same in a
// call (app.cpp boot_press): a press enters standby, a hold hangs up, filling the red half as it goes (set_call_hold).
constexpr int CALL_W = 216, CALL_H = 76, CALL_Y = 396, CALL_EXT = 10, CALL_GAP = 12, HANG_PAD = 14;
constexpr int CALL_SLIDE = 24;  // a finger moved further than this from where it pressed is a swipe, not a tap
constexpr uint32_t CALL_LIVE_MS = 400;
lv_point_t s_call_pressed_at{};
uint32_t s_call_shown_at = 0;  // the pill showed then
bool s_call_meant = false;     // the press on a button counts: on its area, and not as the pill showed
static_assert(CALL_Y - CALL_H / 2 - CALL_EXT == ui::CALL_TOP, "ui.h CALL_TOP is the pill's top");
constexpr uint32_t HANG_RED = 0xE5484D, HANG_RED_DOWN = 0xB8343A, MUTE_BG = 0x2A2A2E, MUTE_BG_DOWN = 0x4A4A50;
constexpr uint32_t MUTED_DOWN = 0xC98A1A;  // paint::AMBER, pressed
lv_obj_t* s_call_btn[2] = {};  // Mute, Hang up
float s_call_hold = -1;        // the top button held to hang up, 0..1; < 0: not held
// Without the pill, small circles low in the middle instead (10 px more round each counts): the mic-off one while
// muted (s_call_badge), and a red one with the handset while the top button is held to hang up (s_call_hang_badge),
// a ring filling round it. Both at once: side by side.
constexpr int BADGE_D = 60, BADGE_Y = 408, BADGE_DX = 38;
bool s_call_hang_badge = false;
float badge_x(bool hang) {
    return W / 2.0f + (s_call_badge && s_call_hang_badge ? (hang ? BADGE_DX : -BADGE_DX) : 0);
}

// Each object as half the pill, or as its circle.
void place_call() {
    const bool badge[2] = {s_call_badge, s_call_hang_badge};
    for (int i = 0; i < 2; i++) {
        lv_obj_t* b = s_call_btn[i];
        if (badge[i]) {
            lv_obj_set_size(b, BADGE_D + 2 * CALL_EXT, BADGE_D + 2 * CALL_EXT);
            lv_obj_set_pos(b, (int)badge_x(i == 1) - BADGE_D / 2 - CALL_EXT, BADGE_Y - BADGE_D / 2 - CALL_EXT);
        } else {  // half the screen under CALL_TOP
            lv_obj_set_size(b, W / 2, H - ui::CALL_TOP);
            lv_obj_set_pos(b, i ? W / 2 : 0, ui::CALL_TOP);
        }
    }
}

void call_draw_cb(lv_event_t* e) {
    lv_obj_t* o = lv_event_get_target_obj(e);
    paint::Painter p{lv_event_get_layer(e)};
    const bool hang = o == s_call_btn[1], down = lv_obj_has_state(o, LV_STATE_PRESSED) && s_call_meant;
    const float br = BADGE_D / 2.0f;
    if (!hang && s_call_badge) {  // amber with the struck-through mic, as Mute while muted
        const float bx = badge_x(false);
        p.disc(bx, BADGE_Y, br, down ? MUTED_DOWN : paint::AMBER);
        p.mic(bx, BADGE_Y, 30, paint::BLACK, 255, true);
        return;
    }
    if (hang && s_call_hang_badge) {  // red with the handset, and the hold as a white ring filling clockwise from the top
        const float bx = badge_x(true), hold = std::clamp(s_call_hold, 0.0f, 1.0f);
        p.disc(bx, BADGE_Y, br, HANG_RED);
        p.ring(bx, BADGE_Y, br - 3, 4, paint::WHITE, 60);
        if (hold > 0) p.arc(bx, BADGE_Y, br - 3, 4, 270, 270 + 360 * hold, paint::WHITE);
        p.hangup(bx, BADGE_Y, 34, paint::WHITE, 255, HANG_RED);
        return;
    }
    const float px = W / 2.0f - CALL_W / 2.0f, py = CALL_Y - CALL_H / 2.0f, r = CALL_H / 2.0f;
    // This half, CALL_GAP between the two.
    const float x0 = hang ? W / 2.0f + CALL_GAP / 2.0f : px, x1 = hang ? px + CALL_W : W / 2.0f - CALL_GAP / 2.0f;
    const float cx = (x0 + x1) / 2 + (hang ? -4 : 4), cy = CALL_Y;  // the icons a little toward the seam
    const lv_area_t old = p.clip(x0, py, x1, py + CALL_H);
    if (hang) {
        const uint32_t bg = down ? HANG_RED_DOWN : HANG_RED;
        p.rect(px, py, CALL_W, CALL_H, r, bg);
        if (s_call_hold >= 0) {  // the top button's hold, filling from the seam
            const lv_area_t o2 = p.clip(x0, py, x0 + (x1 - x0) * std::min(s_call_hold, 1.0f), py + CALL_H);
            p.rect(px, py, CALL_W, CALL_H, r, paint::WHITE, 70);
            p.unclip(o2);
        }
        p.hangup(cx, cy, 50, paint::WHITE, 255, bg);
    } else if (s_mic_off) {  // amber with the struck-through mic, as everywhere the microphone is off
        p.rect(px, py, CALL_W, CALL_H, r, down ? MUTED_DOWN : paint::AMBER);
        p.mic(cx, cy, 40, paint::BLACK, 255, true);
    } else if (cur_jarvis()) {  // in the HUD's colours: its cyan outline
        p.rect(px, py, CALL_W, CALL_H, r, paint::HUD_SHEET, down ? 200 : 255);
        p.frame(px, py, CALL_W, CALL_H, r, 3, paint::HUD_CYAN);
        p.rect(x1 - 3, py, 3, CALL_H, 0, paint::HUD_CYAN);  // the outline, closed where the gap cuts it
        p.mic(cx, cy, 40, paint::HUD_CYAN);
    } else {
        p.rect(px, py, CALL_W, CALL_H, r, down ? MUTE_BG_DOWN : MUTE_BG);
        p.mic(cx, cy, 40, paint::WHITE);
    }
    p.unclip(old);
}

// A press at p on a call button counts: not as the pill shows, and for Hang up's half of the pill, only on it.
bool call_meant(lv_obj_t* o, lv_point_t p) {
    if (!s_call_on) return true;  // a badge: its object is its touch area
    if (lv_tick_elaps(s_call_shown_at) < CALL_LIVE_MS) return false;
    if (o != s_call_btn[1]) return true;
    return p.x >= W / 2 + CALL_GAP / 2 && p.x <= W / 2 + CALL_W / 2 + HANG_PAD &&
           p.y <= CALL_Y + CALL_H / 2 + HANG_PAD;
}

void call_event_cb(lv_event_t* e) {
    lv_obj_t* o = lv_event_get_target_obj(e);
    switch (lv_event_get_code(e)) {
        case LV_EVENT_PRESSED:
            lv_indev_get_point(lv_indev_active(), &s_call_pressed_at);
            s_call_meant = call_meant(o, s_call_pressed_at);
            lv_obj_invalidate(o);  // the pressed colour
            break;
        case LV_EVENT_RELEASED:
        case LV_EVENT_PRESS_LOST:
            lv_obj_invalidate(o);
            break;
        case LV_EVENT_CLICKED: {  // a held press counts too: these are meant
            if (!s_call_meant) break;
            lv_point_t p{};
            lv_indev_get_point(lv_indev_active(), &p);
            const int dx = p.x - s_call_pressed_at.x, dy = p.y - s_call_pressed_at.y;
            if (dx * dx + dy * dy > CALL_SLIDE * CALL_SLIDE) break;  // a swipe across them
            if (s_cb.on_action) s_cb.on_action(o == s_call_btn[1] ? ui::Action::HangUp : ui::Action::Mute);
            break;
        }
        default: break;
    }
}

// ------------------------------------------------------------ plumbing ---

void refresh_reply_stop();
void update_page_hint();

// The status line's words, its first line's top at y and wrapped w wide, as big as the text size asks, or a size
// smaller, down to Smaller's, while the round screen hasn't the room for them there (under a bot's face two lines, under
// an assistant's own picture one); too long even at Smaller's, the lines past the screen's edge go, and the last one
// left ends with an ellipsis.
void status_fit(int y, int w) {
    const char* text = status_words();
    int size = paint::text_size(), lines = 0, fit = 0;
    for (;; size--) {
        fit = paint::round_lines(text, paint::text_font(size), (float)w, paint::CX, (float)y, FIT_INSET, 0, &lines);
        if (fit == lines || size == 0) break;
    }
    const lv_font_t* f = paint::text_font(size);
    if (fit < lines) fit = paint::round_lines(text, f, (float)w, paint::CX, (float)y, 0, 0, &lines);  // on the glass at all
    if (lv_obj_get_style_text_font(s_status, LV_PART_MAIN) != f) lv_obj_set_style_text_font(s_status, f, 0);
    lv_obj_set_height(s_status, fit < lines ? std::max(1, fit) * paint::text_line_h(f) : LV_SIZE_CONTENT);
}

void apply_visibility() {
    status::refresh();  // the levels' parts follow the scene, the layout and hints
    refresh_reply_stop();
    update_page_hint();
    auto vis = [](lv_obj_t* o, bool on) {
        if (!o) return;
        if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    };
    const ui::CustomScene* custom = cur_custom();
    // The quick panel's dial has the place round the home screen's middle, and round a disc the settings have it
    // too: the words, the wave and the call's buttons give way while they show. During a tutorial lesson, a bot
    // speaking up on its own also keeps the call buttons and word pill hidden while the lesson's caption stays.
    const bool over = shade::shown() || (custom && custom->disc_r && wizard::shown());
    const bool call_over = over || tutorial::shown();
    vis(s_tv, true);
    vis(s_call_btn[0], (s_call_on || s_call_badge) && !s_scrolling && !call_over);
    vis(s_call_btn[1], (s_call_on || s_call_hang_badge) && !s_scrolling && !call_over);
    if (custom) {
        // Provider's own screen: it shows the state itself. Hints and errors and the word pill (captions)
        // on top of it. A hint or error goes where the scene says, unless the call's buttons have that place.
        const bool idle = s_face == ui::Face::Idle;
        // Hints on black, as many lines as the round screen has room for there.
        lv_obj_set_style_text_color(s_status, hex(idle ? 0xB0B0B0 : 0xD0D0D0), 0);
        lv_obj_set_width(s_status, custom->hint_w);
        lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, custom->hint_y);
        status_fit(custom->hint_y, custom->hint_w);
        vis(s_status, s_want_status && !s_scrolling && !over && (!s_call_on || tutorial::shown()));
        vis(s_pill, s_want_pill && !s_scrolling && !call_over);
        vis(s_you, false);
        vis(s_you_text, false);
        vis(s_wave, false);
        lv_obj_set_pos(s_pill, (W - PILL_W) / 2, PILL_Y_BRIEF - PILL_H / 2);
        return;
    }
    lv_obj_set_style_text_color(s_status, hex(0xD0D0D0), 0);
    if (cur_jarvis()) {
        // HUD: no words, no waveform. The HUD draws hints in the state word's place itself, so the status label stays hidden.
        vis(s_status, false);
        vis(s_pill, false);
        vis(s_you, false);
        vis(s_you_text, false);
        vis(s_wave, false);
        return;
    }
    lv_obj_set_width(s_status, STATUS_W);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, STATUS_Y - paint::text_line_h() / 2);
    status_fit(STATUS_Y - paint::text_line_h() / 2, STATUS_W);
    const bool convo = s_layout == ui::Layout::Convo;
    // The tutorial's lessons on the bot pages draw their own words: the line stays, the label doesn't show.
    vis(s_status, s_want_status && !s_scrolling && !convo && !over && !tutorial::own_caption());
    vis(s_pill, s_want_pill && !s_scrolling && !call_over);
    vis(s_you, s_want_you && !s_scrolling && convo && !over);
    vis(s_you_text, s_want_you && !s_scrolling && convo && !over);
    vis(s_wave, convo && !s_scrolling && !call_over);
    const int pill_y = convo ? PILL_Y_CONVO : (is_group(s_page) ? PILL_Y_GROUP : PILL_Y_BRIEF);
    lv_obj_set_pos(s_pill, (W - PILL_W) / 2, pill_y - PILL_H / 2);
}

void show_status() {
    const char* text = status_words();
    s_want_status = *text != 0;
    if (s_want_status && std::strcmp(lv_label_get_text(s_status), text) != 0) lv_label_set_text(s_status, text);
    if (lv_obj_t* hud = active_hud_obj()) lv_obj_invalidate(hud);  // a new hint replacing another one
    apply_visibility();
}

void reset_anim() {
    s_a = AnimState{};
    s_a.lay = s_layout == ui::Layout::Convo ? 1.0f : 0.0f;
    s_a.next_blink = lv_tick_get() + 1500;
    s_a.next_look = lv_tick_get() + 1200;
    s_a.t0 = lv_tick_get();
    memset(s_bars, 0, sizeof(s_bars));
    s_dirty_valid = false;
}

// At rest most ticks change nothing one can see: the face bobs a pixel a few times a second, turns a little, and
// blinks now and then. What a frame of the page's face would show, in the steps one can see (a pixel, the steps a
// ready-made pose is remade at, a twentieth of a blink): the same as at the last tick, it isn't drawn again. On
// the puck that was a face drawn 19 times a second, all of the screen's task, for some 10 that differ.
uint32_t s_rest_look = 0;
bool rest_unchanged() {
    if (charge::moving()) return false;  // the cable's moment: the face moves and lights, whatever its look says
    if (bot_moving()) return false;      // and what an extension makes it do by itself
    if (s_face != ui::Face::Idle || s_a.think > 0 || sending() || s_page >= (int)s_pages.size()) {
        s_rest_look = 0;
        return false;
    }
    const Page& pg = s_pages[s_page];
    if (pg.scene != ui::Scene::Bots || pg.members.empty()) {
        s_rest_look = 0;
        return false;
    }
    const Pose p = pose_for(s_page);
    uint32_t h = 2166136261u;
    auto add = [&h](float v) { h = (h ^ (uint32_t)lroundf(v)) * 16777619u; };
    add((float)s_page), add(p.lay * 200), add(p.dial * 200);
    h = (h ^ worn_look()) * 16777619u;  // what it wears came, went or moved
    if (const auto* renderer = page_renderer(s_page)) {
        if (!renderer->look) return false;
        const Member& m = pg.members.back();
        h = (h ^ renderer->look(m.shape, photos::get(m.agent), custom_pose(s_page, p))) * 16777619u;
    } else {
        const float t = idle_t();
        add(p.cx), add(p.cy), add(p.size / 0.6f), add(p.blink * 20), add(p.look_x * 300), add(p.look_y * 300), add(p.level * 200);
        for (const Member& m : pg.members)
            if (photos::get(m.agent)) add(20 * std::sin(t * 2 * PI / 3.4f));  // a picture's ring breathes
        if (pg.members.size() == 1) add((pg.members[0].tilt + std::sin(t * 2 * PI / 5.3f) * 1.8f) / 0.4f);
        else add(std::sin(t * 2 * PI / 4.1f) * 2.0f / 0.4f);  // a room's two rock together
    }
    if (!h) h = 1;
    const bool same = h == s_rest_look;
    s_rest_look = h;
    return same;
}

void invalidate_avatar() {
    if (s_page >= (int)s_pages.size()) return;
    lv_obj_t* av = s_pages[s_page].av;
    Pose p = pose_for(s_page);
    lv_area_t a = avatar_bounds(s_page, p);
    lv_area_t c;
    lv_obj_get_coords(av, &c);
    lv_area_move(&a, c.x1, c.y1);
    lv_area_t u = a;
    if (s_dirty_valid) {
        u.x1 = std::min(u.x1, s_dirty_prev.x1);
        u.y1 = std::min(u.y1, s_dirty_prev.y1);
        u.x2 = std::max(u.x2, s_dirty_prev.x2);
        u.y2 = std::max(u.y2, s_dirty_prev.y2);
    }
    s_dirty_prev = a;
    s_dirty_valid = true;
    lv_obj_invalidate_area(av, &u);
}

// The answer dots sit under the status tab, which moves as it dims; they give way to the glance and a conversation.
void place_news_dots() {
    const int y = status::news_y();
    const bool shown = status::news_shown() && shade::disc() <= 0;  // the dial's status has their place
    if (y == s_news_y && shown == s_news_shown) return;
    s_news_y = y;
    s_news_shown = shown;
    auto place = [&](lv_obj_t* dot) {
        if (!dot) return;
        lv_obj_set_y(dot, y - NEWS_DOT / 2);
        lv_obj_set_style_opa(dot, shown ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    };
    for (const Page& pg : s_pages) {
        place(pg.dot);
        place(pg.clone_dot);
    }
}

// ------------------------------------------------------------ swipe down ---
// The quick panel (shade.cpp) comes down with a finger that presses in the upper part of a home screen and moves down,
// more than sideways, in any phase of a conversation. Measured from the press point, as the sideways swipe is (this
// touch panel's readings make LVGL's own gesture detection unreliable). Once it is a pull, LVGL waits for the
// release, so the press can't also end as a tap, a hold or a sideways swipe, and the finger is followed from here
// every tick. A tap on the tab does what a pull let go does: the panel comes down by itself.
constexpr int PULL_BAND = 180;         // a pull starts above this: the upper 40% of the screen, not just by the edge
// A tap opens it on the tab alone (where the HUD has its marker): its capsule and this much round it, about
// 164 x 84 px. Anywhere else a tap talks: the band under the tab holds the top of a raised face and the word pill.
constexpr int TAP_PAD = 20;
constexpr int PULL_START = 10;         // down this far, and more than sideways
constexpr float TAB_STRETCH = 46;      // normal mode: the tab stretches this far before the sheet comes (status-g-pull)
constexpr uint32_t WAKE_GUARD_MS = 800;  // the touch that woke the puck from light sleep only wakes it (app.cpp)
// A tap is a press that didn't move: within TAP_SLOP of where it began. Without it a swipe that went nowhere (up or
// down the face; sideways on a screen with no pages) started a conversation. A hold stays within HOLD_SLOP: a slow
// drag isn't one.
constexpr int TAP_SLOP = 16, HOLD_SLOP = 12;
// Press and hold opens the settings after ui::HOLD_MS. From HOLD_SHOWN_MS a ring fills round the edge, as the
// settings' own "Hold to close" does, so the hold is seen coming and can be given up by moving or lifting.
constexpr uint32_t HOLD_SHOWN_MS = 300;

// The press on a home screen.
struct Pull {
    lv_indev_t* indev = nullptr;
    lv_point_t from{};
    uint32_t at = 0;     // when it began
    bool down = false;   // the finger is still on the home screen
    int moved = 0;       // the farthest it has been from where it began, px
    bool held = false;   // it lasted ui::HOLD_MS: no more of a hold to show
    bool armed = false;  // pressed in the band: may become a pull
    bool on = false;     // it is one: the finger holds the panel
    bool tap = false;    // pressed on the tab: a tap opens the panel
};
Pull s_pull;
bool s_dimmed = false;  // ui::dimmed() until ui::woke()
uint32_t s_woke_at = 0;

// The pages turn under a finger only at rest: not under the quick panel, not while a conversation is on (a hand
// holding the puck ended it with a swipe), not on a dim screen (that touch only wakes it).
void pages_follow() {
    if (s_tv) lv_obj_set_flag(s_tv, LV_OBJ_FLAG_SCROLLABLE, !shade::shown() && !s_call_live && !s_dimmed);
}

// Lower-rim page indicator: dots along the bottom edge and the bot's name, shown for 2 s after the screen wakes or a
// swipe settles (when there are two or more pages, never during a conversation or over hints/call pills). A name too
// long for its room slides through it once, as the quick panel's network name does (paint::marquee_shift), and the
// indicator stays until the name's end has shown.
constexpr int PAGE_HINT_TOP = 370;
constexpr int PAGE_NAME_Y = 398;
constexpr float PAGE_DOTS_R = 212.0f;
constexpr float PAGE_DOT_STEP = 4.6f;  // degrees between dots along the lower rim
constexpr int PAGE_DOT_MAX = 9;
constexpr uint32_t PAGE_HINT_MS = 2000;
constexpr uint32_t PAGE_HINT_FADE_MS = 350;
lv_obj_t* s_page_hint = nullptr;
bool s_page_hint_on = false;
uint32_t s_page_hint_at = 0;
int s_page_hint_opa = 0;
int s_page_hint_page = -1;
int s_page_hint_count = 0;
int s_page_hint_shift = 0;  // the name's slide, as drawn
constexpr uint32_t PAGE_NAME_WAIT_MS = 800;

// The name the indicator shows over its dots, or null: a room draws its name under its two avatars, and the HUD its
// title inside the ring.
const std::string* page_hint_name() {
    if (s_page < 0 || s_page >= (int)s_pages.size()) return nullptr;
    const Page& pg = s_pages[s_page];
    const bool room = pg.scene == ui::Scene::Bots && !page_renderer(s_page) && is_group(s_page);
    return room || pg.scene == ui::Scene::Jarvis || pg.name.empty() ? nullptr : &pg.name;
}
float page_name_room() { return paint::chord(PAGE_NAME_Y + 14, 22) * 2.0f; }
// How far the name is past its room (<= 0: it fits).
float page_name_over() {
    const std::string* name = page_hint_name();
    return name ? (float)paint::text_w_of(name->c_str()) - page_name_room() : 0;
}
// How long the indicator shows: a cut name waits, slides to its end and rests there.
uint32_t page_hint_ms() {
    const float over = page_name_over();
    if (over <= 0) return PAGE_HINT_MS;
    const uint32_t slide = (uint32_t)(over * 1000 / paint::MARQUEE_PX_S);
    return std::max(PAGE_HINT_MS, PAGE_NAME_WAIT_MS + slide + paint::MARQUEE_REST_MS);
}
float page_name_shift() {
    const std::string* name = page_hint_name();
    if (!name || !s_page_hint_on) return 0;
    return paint::marquee_shift((float)paint::text_w_of(name->c_str()), page_name_room(), lv_tick_elaps(s_page_hint_at),
                                PAGE_NAME_WAIT_MS, 1);
}

bool page_hint_allowed() {
    return s_pages.size() >= 2 && s_page >= 0 && s_page < (int)s_pages.size() &&
           (!s_want_status || cur_scene() != ui::Scene::Custom) && !s_scrolling && !s_call_live &&
           s_layout == ui::Layout::Brief && s_face == ui::Face::Idle && s_a.lay < 0.01f && !s_want_pill &&
           !s_call_on && !s_call_badge && !s_call_hang_badge && !s_dimmed && !s_notice && !shade::shown() &&
           !wizard::shown() && !tutorial::shown() && !ui::lock_shown();
}

void update_page_hint() {
    if (!s_page_hint) return;
    if (s_call_live || s_dimmed) s_page_hint_on = false;
    int opa = 0;
    if (s_page_hint_on && page_hint_allowed()) {
        const uint32_t age = lv_tick_elaps(s_page_hint_at), life = page_hint_ms();
        if (age >= life) {
            s_page_hint_on = false;
        } else if (age > life - PAGE_HINT_FADE_MS) {
            const float k = 1.0f - (float)(age - (life - PAGE_HINT_FADE_MS)) / PAGE_HINT_FADE_MS;
            opa = (int)std::lround(255.0f * paint::ease(k));
        } else {
            opa = 255;
        }
    }
    const bool show = opa > 2;
    const bool was_hidden = lv_obj_has_flag(s_page_hint, LV_OBJ_FLAG_HIDDEN);
    if (show) lv_obj_remove_flag(s_page_hint, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_page_hint, LV_OBJ_FLAG_HIDDEN);
    if (show && (was_hidden || opa != s_page_hint_opa || s_page != s_page_hint_page ||
                 (int)s_pages.size() != s_page_hint_count)) {
        s_page_hint_opa = opa;
        s_page_hint_page = s_page;
        s_page_hint_count = (int)s_pages.size();
        lv_obj_invalidate(s_page_hint);
    } else if (show && (int)page_name_shift() != s_page_hint_shift) {  // the name sliding through its room: its line
        const int h = paint::text_line_h(), half = (int)(page_name_room() / 2) + 1;
        const lv_area_t line = {(int)paint::CX - half, PAGE_NAME_Y - h, (int)paint::CX + half, PAGE_NAME_Y + h};
        lv_obj_invalidate_area(s_page_hint, &line);
    } else if (!show) {
        s_page_hint_opa = 0;
    }
}

void show_page_hint() {
    if (s_pages.size() < 2 || s_call_live || s_dimmed) return;
    s_page_hint_on = true;
    s_page_hint_at = lv_tick_get();
    update_page_hint();
}

void page_hint_draw_cb(lv_event_t* e) {
    if (s_page_hint_opa <= 2 || s_page < 0 || s_page >= (int)s_pages.size()) return;
    const int n = (int)s_pages.size();
    if (n < 2) return;
    paint::Painter p{lv_event_get_layer(e)};
    p.alpha = s_page_hint_opa / 255.0f;
    // Assistant name above the lower-rim dots. One that fits is centred; a longer one keeps its room, cut with an
    // ellipsis until it slides through it. A bot's page is black there, so its letters fade at the room's edges; an
    // assistant's own picture may not be, and there they are only cut.
    const bool jarvis = s_pages[s_page].scene == ui::Scene::Jarvis;
    s_page_hint_shift = 0;
    if (const std::string* name = page_hint_name()) {
        const float room = page_name_room();
        if (p.text_w(name->c_str()) <= room) {
            p.text(paint::CX, PAGE_NAME_Y, name->c_str(), paint::G1, paint::text_font());
        } else {
            const float shift = page_name_shift();
            const bool on_black = s_pages[s_page].scene == ui::Scene::Bots && !page_renderer(s_page);
            s_page_hint_shift = (int)shift;
            paint::marquee_text(p, paint::CX - room / 2, PAGE_NAME_Y, room, *name, shift, paint::G1, paint::text_font(),
                                0, "\xE2\x80\xA6", on_black ? (int32_t)paint::BLACK : -1);
        }
    }
    // Dots along the lower rim, active one brighter and larger; windowed when there are many pages.
    const int count = std::min(n, PAGE_DOT_MAX);
    const int start = n <= PAGE_DOT_MAX ? 0 : std::clamp(s_page - PAGE_DOT_MAX / 2, 0, n - PAGE_DOT_MAX);
    for (int i = 0; i < count; i++) {
        const int idx = start + i;
        const float rad = (90.0f - (i - (count - 1) * 0.5f) * PAGE_DOT_STEP) * PI / 180.0f;
        const float x = paint::CX + PAGE_DOTS_R * std::cos(rad);
        const float y = paint::CY + PAGE_DOTS_R * std::sin(rad);
        const bool cur = idx == s_page;
        const bool edge = !cur && ((i == 0 && start > 0) || (i == count - 1 && start + count < n));
        const float r = cur ? 4.8f : edge ? 2.2f : 3.2f;
        if (jarvis) p.disc(x, y, r + 2.0f, 0x000000, 170);
        p.disc(x, y, r, cur ? paint::WHITE : paint::G2, cur ? 255 : edge ? 150 : 190);
    }
}

// A hold opens the settings: not during a conversation, and not for a guest (the settings lock), as the app has it
// (on_long_press).
bool hold_opens() { return !s_call_live && !shade::quick().locked; }

// The hold on its way, 0..1 from HOLD_SHOWN_MS to ui::HOLD_MS; < 0: none to show. Nor a moment past ui::HOLD_MS,
// whatever became of the press: the ring never stays.
float hold_fill() {
    if (!s_pull.down || s_pull.held || s_pull.on || s_scrolling || shade::shown()) return -1;
    if (s_pull.moved >= HOLD_SLOP || !hold_opens()) return -1;
    const uint32_t t = lv_tick_elaps(s_pull.at);
    if (t < HOLD_SHOWN_MS || t > ui::HOLD_MS + 200) return -1;
    return std::min(1.0f, (float)(t - HOLD_SHOWN_MS) / (ui::HOLD_MS - HOLD_SHOWN_MS));
}

lv_obj_t* s_hold = nullptr;  // its ring, over the home screens
float s_hold_drawn = -1;

// Clickable "Tap to stop" pill shown over settings, quick panel or tutorial when a bot speaks up on its own.
constexpr int REPLY_STOP_W = 240, REPLY_STOP_H = 56;
constexpr int REPLY_STOP_Y_BOT = 418, REPLY_STOP_Y_PANEL = 148, REPLY_STOP_Y_TOP = 44;
lv_obj_t* s_reply_stop = nullptr;
bool s_reply_stop_on = false;
int s_reply_stop_y = REPLY_STOP_Y_BOT;

void reply_stop_draw_cb(lv_event_t* e) {
    if (!s_reply_stop_on) return;
    paint::Painter p{lv_event_get_layer(e)};
    const bool down = lv_obj_has_state(s_reply_stop, LV_STATE_PRESSED);
    const char* s = "Tap to stop";
    constexpr float sq = 10.0f, gap = 10.0f;
    const float h = (float)std::max(38, paint::text_line_h() + 12);
    const float tw = (float)p.text_w(s), total = sq + gap + tw;
    const float w = total + 32.0f, x0 = paint::CX - w / 2, y = (float)s_reply_stop_y;
    p.rect(x0, y - h / 2, w, h, h / 2, down ? 0x361B1D : 0x1E1E24, 242);
    p.frame(x0, y - h / 2, w, h, h / 2, 2, HANG_RED, 200);
    const float left = paint::CX - total / 2;
    p.rect(left, y - sq / 2, sq, sq, 2, HANG_RED);
    p.text(left + sq + gap, y, s, paint::WHITE, paint::text_font(), 255, -1);
}

void reply_stop_event_cb(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_obj_invalidate(s_reply_stop);
    } else if (code == LV_EVENT_CLICKED) {
        if (s_cb.on_action) s_cb.on_action(ui::Action::HangUp);
    }
}

void refresh_reply_stop() {
    if (!s_reply_stop) return;
    const bool overlay = shade::shown() || wizard::shown() || tutorial::shown();
    const bool show = s_reply_stop_on && overlay && !s_notice && !ui::lock_shown();
    if (!show) {
        lv_obj_add_flag(s_reply_stop, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    s_reply_stop_y = wizard::shown() ? REPLY_STOP_Y_BOT : shade::shown() ? REPLY_STOP_Y_PANEL : REPLY_STOP_Y_TOP;
    lv_obj_set_pos(s_reply_stop, (W - REPLY_STOP_W) / 2, s_reply_stop_y - REPLY_STOP_H / 2);
    lv_obj_remove_flag(s_reply_stop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s_reply_stop);
}

// The top button's hold ring, on lv_layer_top() (under lockscreen): outside a call (600 ms..5 s) with "Keep holding
// for setup". Not during a call: there the hold fills Hang up (set_call_hold), which shows it well enough.
lv_obj_t* s_boot_hold = nullptr;
float s_boot_hold_p = -1;
float s_boot_hold_drawn = -1;
bool s_boot_hold_setup_drawn = false;
uint32_t s_boot_hold_at = 0;  // when the label showed: a label too long for its pill scrolls (paint::marquee_shift)
int s_boot_hold_shift = 0;    // as drawn

// "Keep holding for setup", in a pill under the tab's place; at a large text size it doesn't fit, and it slides
// through the pill once, starting half a second after it shows, so all of it is read well before the 5 s are up.
constexpr const char* BOOT_HOLD_LABEL = "Keep holding for setup";
constexpr float BOOT_HOLD_LABEL_Y = 114;
constexpr uint32_t BOOT_HOLD_WAIT_MS = 500;

float boot_hold_label_h() { return (float)std::max(40, paint::text_line_h() + 12); }

float boot_hold_shift(paint::Painter& p, float room) {
    return paint::marquee_shift((float)p.text_w(BOOT_HOLD_LABEL), room, lv_tick_elaps(s_boot_hold_at), BOOT_HOLD_WAIT_MS,
                                1);
}

void boot_hold_draw_cb(lv_event_t* e) {
    const float fill = s_boot_hold_p;
    if (fill < 0) return;
    paint::Painter p{lv_event_get_layer(e)};
    const float y = BOOT_HOLD_LABEL_Y, h = boot_hold_label_h();
    const float w = std::min((float)p.text_w(BOOT_HOLD_LABEL) + 32.0f, 2.0f * paint::chord(y - h / 2, 14));
    const float x0 = paint::CX - w / 2, room = w - 24;
    p.rect(x0, y - h / 2, w, h, h / 2, 0x16161C, 240);
    p.frame(x0, y - h / 2, w, h, h / 2, 2, paint::G4, 240);
    if (p.text_w(BOOT_HOLD_LABEL) <= room) {
        p.text(paint::CX, y, BOOT_HOLD_LABEL, paint::WHITE, paint::text_font());
        s_boot_hold_shift = 0;
    } else {
        const float shift = boot_hold_shift(p, room);
        s_boot_hold_shift = (int)shift;
        paint::marquee_text(p, x0 + 12, y, room, BOOT_HOLD_LABEL, shift, paint::WHITE, paint::text_font(), 0,
                            "\xE2\x80\xA6", 0x16161C);
    }
    p.hold_ring(fill);
}

void refresh_boot_hold() {
    if (!s_boot_hold) return;
    const float fill = s_boot_hold_p;
    const bool setup = s_boot_hold_p >= 0;
    const float was = s_boot_hold_drawn;
    const bool was_setup = s_boot_hold_setup_drawn;
    s_boot_hold_drawn = fill;
    s_boot_hold_setup_drawn = setup;
    if (fill < 0) {
        if (was >= 0) {
            lv_obj_add_flag(s_boot_hold, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(s_boot_hold);
        }
        return;
    }
    if (was < 0 || setup != was_setup || fill < was) {
        lv_obj_remove_flag(s_boot_hold, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_boot_hold);
        lockscreen::raise();
        lv_obj_invalidate(s_boot_hold);
        return;
    }
    if (setup) {  // the label sliding through its pill: its line alone
        const float h = boot_hold_label_h();
        const float w = std::min((float)paint::text_w_of(BOOT_HOLD_LABEL) + 32.0f,
                                 2.0f * paint::chord(BOOT_HOLD_LABEL_Y - h / 2, 14));
        const float tw = (float)paint::text_w_of(BOOT_HOLD_LABEL);
        if ((int)paint::marquee_shift(tw, w - 24, lv_tick_elaps(s_boot_hold_at), BOOT_HOLD_WAIT_MS, 1) !=
            s_boot_hold_shift) {
            const lv_area_t line = {0, (int)(BOOT_HOLD_LABEL_Y - h / 2), W - 1, (int)(BOOT_HOLD_LABEL_Y + h / 2)};
            lv_obj_invalidate_area(s_boot_hold, &line);
        }
    }
    if (fill == was) return;
    const int r = (int)(paint::HOLD_RING_R + paint::HOLD_RING_W / 2) + 1, w = (int)paint::HOLD_RING_W + 2;
    lv_area_t a;
    lv_draw_arc_get_area(W / 2, H / 2, (uint16_t)r, (270 + (int)(360 * was)) % 360, (271 + (int)(360 * fill)) % 360, w,
                         false, &a);
    lv_area_increase(&a, 2, 2);
    lv_obj_invalidate_area(s_boot_hold, &a);
}

void hold_draw_cb(lv_event_t* e) {
    if (s_hold_drawn < 0) return;
    paint::Painter p{lv_event_get_layer(e)};
    p.hold_ring(s_hold_drawn);
}

// Every tick: the ring comes, fills and goes. As it fills, only the piece lit since the last tick is drawn again.
void hold_tick() {
    const float h = hold_fill(), was = s_hold_drawn;
    if (h == was) return;
    s_hold_drawn = h;
    if (h < 0 || was < 0) {
        lv_obj_set_flag(s_hold, LV_OBJ_FLAG_HIDDEN, h < 0);
        lv_obj_invalidate(s_hold);
        return;
    }
    const int r = (int)(paint::HOLD_RING_R + paint::HOLD_RING_W / 2) + 1, w = (int)paint::HOLD_RING_W + 2;
    lv_area_t a;
    lv_draw_arc_get_area(W / 2, H / 2, (uint16_t)r, (270 + (int)(360 * was)) % 360, (271 + (int)(360 * h)) % 360, w,
                         false, &a);
    lv_area_increase(&a, 2, 2);
    lv_obj_invalidate_area(s_hold, &a);
}

// How far the panel is open with the finger dy px below where it pressed.
float pull_open(int dy) {
    const float d = ui::tab_home() ? dy - TAB_STRETCH : (float)dy;
    return std::max(0.0f, d) / H;
}

void pull_press(lv_point_t p) {
    s_pull = Pull{};
    s_pull.indev = lv_indev_active();
    s_pull.from = p;
    s_pull.at = lv_tick_get();
    s_pull.down = true;
    s_pull.armed = p.y < PULL_BAND && lv_tick_elaps(s_woke_at) >= WAKE_GUARD_MS && !shade::shown();
    s_pull.tap = s_pull.armed && std::abs(p.x - W / 2) <= status::tab_width() / 2 + TAP_PAD &&
                 p.y <= status::TAB_TOP + status::TAB_H + TAP_PAD;
    set_pressing(!s_pull.tap);  // a tap on the tab opens the panel: not the face's
}

void pull_move(lv_point_t p) {
    const int dx = p.x - s_pull.from.x, dy = p.y - s_pull.from.y;
    s_pull.moved = std::max(s_pull.moved, (int)std::hypot((float)dx, (float)dy));
    if (s_pull.moved >= TAP_SLOP || s_scrolling) set_pressing(false);  // no longer a tap
    if (!s_pull.armed || s_pull.on) return;
    const ui::PullIs j = ui::pull_judge(s_pull.from.y, dx, dy);
    if (s_scrolling || j == ui::PullIs::No) {
        s_pull.armed = false;  // a sideways swipe, or up
        status::tab_pull(0);
        return;
    }
    if (ui::tab_home()) status::tab_pull(std::min((float)std::max(dy, 0), TAB_STRETCH));  // from the first pixels
    if (j == ui::PullIs::Yes) {
        s_pull.on = true;
        set_pressing(false);
        lv_indev_wait_release(s_pull.indev);
        ui::pull_follow(dy);
    }
}

void pull_release() {
    set_pressing(false);
    if (s_pull.armed && !s_pull.on) status::tab_pull(0);
    s_pull.armed = false;
}

// The panel closes under a pull (the screen dimmed, another screen): the finger, still down, holds nothing.
void drop_pull() {
    s_pull = Pull{};
    set_pressing(false);
    status::tab_pull(0);
}

// Every tick while a pull is on: the finger, read from its input device, until it lifts.
void pull_tick() {
    if (!s_pull.on) return;
    lv_point_t p{};
    lv_indev_get_point(s_pull.indev, &p);
    ui::pull_follow(p.y - s_pull.from.y);
    if (lv_indev_get_state(s_pull.indev) == LV_INDEV_STATE_RELEASED) {
        s_pull = Pull{};
        status::tab_pull(0);
        shade::let_go();
    }
}

void ready_neighbours();
void ring_leds_tick();

void tick_cb(lv_timer_t*) {
    if constexpr (!board::HAS_SCREEN) {
        ring_leds_tick();
        return;
    }
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(7);
#endif
    posed::next_frame();  // a ready-made pose may be remade from here, not during a frame
    s_frame++;
    if (s_wear && s_wear->next_frame) s_wear->next_frame();  // and what an extension keeps for a frame
    anim_tick();
    pull_tick();
    hold_tick();
    shade::tick();
    wizard::tick();
    status::tick();
    charge::tick();
    if (s_bot && s_bot->tick) s_bot->tick();
    tutorial::tick();
    lockscreen::tick();
    update_page_hint();
    if (s_scrolling) {
        tick_primed_neighbors();
        return;
    }
    if (shade::covers() || wizard::covers() || tutorial::covers() || ui::lock_shown()) return;  // over all of it: nothing under it needs drawing
    if (s_face == ui::Face::Idle) ready_neighbours();
    if (cur_scene() == ui::Scene::Custom) return;  // the provider's scene has its own timer (sync_custom_timer)
    if (s_dimmed && s_face == ui::Face::Idle && s_layout == ui::Layout::Brief && s_a.lay == 0 && s_a.think == 0 &&
        !sending() && !bot_moving())
        return;  // dimmed and at rest: freeze idle animations to avoid display DMA and CPU wakeups (what an
                 // extension plays moves on)
    if (cur_scene() == ui::Scene::Jarvis) {
        hud_tick();
        return;
    }
    place_news_dots();
    if (s_pages.empty()) return;
    const ext::PageRenderer* renderer = page_renderer(s_page);
    const uint32_t now = lv_tick_get();

    // Layout morph (time-based so the transition stays crisp even while a call starts).
    static uint32_t s_lay_at = 0;
    const uint32_t lay_dt = s_lay_at ? std::clamp<uint32_t>(now - s_lay_at, 1, 100) : 33;
    s_lay_at = now;
    const float lay_k = 1.0f - std::exp(-(float)lay_dt / 85.0f);
    const float lay_t = s_layout == ui::Layout::Convo ? 1.0f : 0.0f;
    const float prev_lay = s_a.lay;
    s_a.lay = std::fabs(lay_t - s_a.lay) < 0.015f ? lay_t : approach(s_a.lay, lay_t, lay_k);
    const float brief_t = s_want_status ? BRIEF_CY : H / 2.0f;
    const float prev_brief = s_brief_cy;
    s_brief_cy = std::fabs(brief_t - s_brief_cy) < 0.5f ? brief_t : approach(s_brief_cy, brief_t, lay_k);

    // Blink (occasionally double).
    if (now >= s_a.next_blink && s_a.blink_start == 0) s_a.blink_start = now;
    if (s_a.blink_start) {
        float bt = (now - s_a.blink_start) / 150.0f;
        if (bt >= 1.0f) {
            s_a.blink = 0;
            s_a.blink_start = 0;
            if (!s_a.double_blink && frand() < 0.2f) {
                s_a.double_blink = true;
                s_a.next_blink = now + 120;
            } else {
                s_a.double_blink = false;
                s_a.next_blink = now + 2500 + (uint32_t)(frand() * 3500);
            }
        } else {
            s_a.blink = std::sin(PI * bt);
        }
    }

    // Gaze.
    if (now >= s_a.next_look) {
        if (s_face == ui::Face::Listen) {
            s_a.look_tx = 0.06f;
            s_a.look_ty = 0.0f;
        } else if (s_face == ui::Face::Think) {
            s_a.look_tx = (frand() - 0.5f) * 0.16f;
            s_a.look_ty = -0.07f;
        } else {
            s_a.look_tx = frand() < 0.4f ? 0 : (frand() - 0.5f) * 0.14f;
            s_a.look_ty = (frand() - 0.5f) * 0.08f;
        }
        s_a.next_look = now + 900 + (uint32_t)(frand() * 2800);
    }
    s_a.look_x = approach(s_a.look_x, s_a.look_tx, 0.18f);
    s_a.look_y = approach(s_a.look_y, s_a.look_ty, 0.18f);

    // Audio reactivity.
    float lvl = 0;
    if (s_face == ui::Face::Speak) lvl = audio::out_level();
    else if (s_face == ui::Face::Listen) lvl = audio::mic_level() * 0.5f;
    s_a.level = approach(s_a.level, lvl, 0.35f);
    if (renderer) {
        // Yours while listening, and while thinking or speaking too when duplex echo cancellation is active;
        // without it the mic hears the speaker, so listening only. The reply's while it speaks.
        const bool yours = s_face == ui::Face::Listen ? !sending()
                           : (s_face == ui::Face::Speak || s_face == ui::Face::Think) && audio::duplex();
        const float mic_in = s_override_mic >= 0 ? s_override_mic : audio::mic_level();
        const float out_in = s_override_out >= 0 ? s_override_out : audio::out_level();
        const float mic = yours ? std::min(1.0f, mic_in * 1.6f) : 0.0f;
        const float reply = s_face == ui::Face::Speak ? std::min(1.0f, out_in * 1.4f) : 0.0f;
        s_a.mic = approach(s_a.mic, mic, mic > s_a.mic ? 0.5f : 0.2f);
        s_a.reply = approach(s_a.reply, reply, 0.45f);
        for (int i = 0; i < 4; i++) s_a.w[i] = approach(s_a.w[i], i == (int)s_face ? 1.0f : 0.0f, 0.26f);
    }

    // Think morph (convo layout only).
    const bool morph = (s_face == ui::Face::Think || sending()) && s_layout == ui::Layout::Convo && !renderer;
    // The fill moves smoothly toward the upload's progress (it arrives in ~1 s steps).
    if (!sending()) s_a.send = -1;
    else s_a.send = s_a.send < 0 ? s_send : approach(s_a.send, s_send, 0.25f);
    if (morph) {
        if (s_a.think_exit || s_a.think == 0) {
            if (s_a.think == 0) {
                s_a.t0 = now;
                s_a.think = 0.4f;  // the collapse runs from 0.4 to 1
            }
            s_a.think_exit = false;
        }
        s_a.think = std::min(1.0f, s_a.think + 0.033f / 0.75f);
    } else if (s_a.think > 0) {
        if (!s_a.think_exit) {
            s_a.think_exit = true;
            s_a.think = std::max(s_a.think, 0.4f);
        }
        s_a.think = std::max(0.0f, s_a.think - 0.033f / 0.3f);
        if (s_a.think <= 0.4f) s_a.think = 0;
        if (s_a.think == 0) s_a.think_exit = false;
    }

    if (std::fabs(prev_lay - s_a.lay) > 0.0001f || prev_brief != s_brief_cy) {
        invalidate_avatar();
        if (s_layout == ui::Layout::Convo || s_a.lay > 0) lv_obj_invalidate(s_wave);
    } else if (!rest_unchanged()) {
        invalidate_avatar();
    }

    // Live waveform: every bar follows the current level (taller in the middle, a little random per bar), so it
    // stays in place and falls flat as soon as the voice stops. A scrolling history kept moving for 2 s after the
    // voice had ended, which looked out of sync.
    if (now - s_last_bar >= 50) {
        s_last_bar = now;
        float v = 0;
        if (s_face == ui::Face::Listen && !sending()) v = s_override_mic >= 0 ? s_override_mic : audio::mic_level();
        else if (s_face == ui::Face::Speak) v = s_override_out >= 0 ? s_override_out : audio::out_level();
        if (v <= 0.02f) v = 0;
        for (int i = 0; i < WAVE_BARS; i++) {
            const float env = 0.3f + 0.7f * std::sin(PI * (i + 0.5f) / WAVE_BARS);
            const float target = v > 0 ? std::min(1.0f, v * env * (0.5f + 0.7f * frand())) : 0.0f;
            s_bars[i] = approach(s_bars[i], target, target > s_bars[i] ? 0.6f : 0.35f);
            if (s_bars[i] < 0.01f) s_bars[i] = 0;
        }
        if (s_layout == ui::Layout::Convo || s_a.lay > 0) lv_obj_invalidate(s_wave);
    }
}

// The home screens' touches: tap, press and hold, and the start of a swipe down.
void tile_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        pull_release();
        s_pull.down = false;
        return;
    }
    if (shade::shown()) return;
    lv_point_t p{};
    lv_indev_get_point(lv_indev_active(), &p);
    if (code == LV_EVENT_PRESSED) {
        if (s_dimmed) {
            // Dim or off: this touch wakes the puck (the app's on_tap) and is nothing else, however it goes on. As
            // a tap it only woke it, but as a swipe it turned the page too.
            s_pull = Pull{};
            lv_indev_wait_release(lv_indev_active());
            if (s_cb.on_tap) s_cb.on_tap();
        } else {
            if (s_bot && s_bot->pressed) s_bot->pressed();
            pull_press(p);
        }
        return;
    }
    if (code == LV_EVENT_PRESSING) return pull_move(p);
    if (code == LV_EVENT_SHORT_CLICKED) {
        pull_move(p);  // where it lifted counts too
        if (s_pull.moved >= TAP_SLOP) return;
        if (s_bot && s_bot->tapped && s_bot->tapped()) return;  // the tap was for what it was doing, not a conversation
        if (s_pull.tap) shade::open();
        else if (s_cb.on_tap) s_cb.on_tap();
        return;
    }
    if (code == LV_EVENT_LONG_PRESSED) {
        pull_release();
        s_pull.held = true;
        if (s_pull.moved < HOLD_SLOP && s_cb.on_long_press) s_cb.on_long_press();
    }
}

void home_events(lv_obj_t* o) {
    for (lv_event_code_t c : {LV_EVENT_SHORT_CLICKED, LV_EVENT_LONG_PRESSED, LV_EVENT_PRESSED, LV_EVENT_PRESSING,
                              LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(o, tile_event_cb, c, nullptr);
}

// While a swipe moves the pages LVGL repaints all of the tileview, the whole screen, at every step: 24 strips to the
// panel, 30 ms at the least, and the status tab's arcs drawn again each time. What moves is a band of lines: the
// faces, a room's name under them, the answer dots over them (the faces hold still while they slide: anim_tick).
// So a repaint of the screen's whole height asked for during a swipe (the tileview's, and each tile's as it moves) is
// cut to that band (the display's LV_EVENT_INVALIDATE_AREA), unless something is over the pages (a notice, the
// panel, the settings, a lesson), and when the swipe ends the whole screen is painted once, for anything else that
// asked meanwhile.
//
// The band is that of the pages in sight, which are two at most: where the pages stand now, and where they stood
// at the step before (what was drawn there has to go). A face's lines here are closer to it than the box a change
// of it repaints (avatar_bounds, which has room for a voice's growth on every side): a body is as tall as its size,
// turned a few degrees and breathing, and 0.62 of the size each way holds it turned up to 17 degrees.
struct Rows {
    int y1 = H, y2 = -1;
    void add(float a, float b) { y1 = std::min(y1, (int)std::floor(a)), y2 = std::max(y2, (int)std::ceil(b)); }
    void add(const Rows& r) {
        if (r.y2 >= r.y1) y1 = std::min(y1, r.y1), y2 = std::max(y2, r.y2);
    }
};
bool s_building = false;  // build() is cleaning the tileview (its scroll events must not look at the pages)
Rows s_band_now, s_band_was;
int s_band_x = 0;  // the tileview's scroll the band is for

void page_rows(int i, Rows* r) {
    if (i < 0 || i >= (int)s_pages.size()) return;
    const Page& pg = s_pages[i];
    if (pg.scene != ui::Scene::Bots) {
        const int half = pg.custom ? pg.custom->swipe_half_height : 0;
        if (half > 0) r->add(H / 2 - half, H / 2 + half - 1);
        else r->add(0, H - 1);
        return;
    }
    const Pose p = pose_for(i);
    if (!page_renderer(i) && is_group(i)) r->add(p.cy - p.size * 0.56f - 8, p.cy + p.size * 0.62f + 34);  // two, and the name
    else r->add(p.cy - p.size * 0.62f - 8, p.cy + p.size * 0.62f + 8);
    const lv_obj_t* dot = s_pages[i].dot;
    if (dot && !lv_obj_has_flag(dot, LV_OBJ_FLAG_HIDDEN)) {
        const int y = lv_obj_get_y(dot);
        r->add(y - 2, y + NEWS_DOT + 2);
    }
}
// The pages in sight with the tileview scrolled to x: one, or two with the one sliding in.
Rows rows_at(int x) {
    Rows r;
    const int tc = tile_count();
    if (tc == 0) return r;
    const int col = x <= 0 ? 0 : std::min(x / W, tc - 1);
    const int a = col_to_page(col);
    const int b = x > col * W && col + 1 < tc ? col_to_page(col + 1) : -1;
    page_rows(a, &r);
    if (b >= 0) page_rows(b, &r);
    return r;
}
// What an extension puts on a face (ext::Wear) can stand above its face's lines, and is narrow. Lines of the whole
// width up to its top were a third more to send to the panel at each step, and the panel's scan caught the last of
// them up: it came out in steps. So its part above the band is repainted only as wide as it is: where the ones in
// sight are, and where they were.
struct Tops {
    lv_area_t a[2];
    int n = 0;
};
Tops s_tops_now, s_tops_was;
Tops tops_at(int x) {
    Tops h;
    const int tc = tile_count();
    if (tc == 0) return h;
    const int col = x <= 0 ? 0 : std::min(x / W, tc - 1);
    for (int c = col; c <= col + 1 && c < tc; c++) {
        if (c > col && x <= col * W) break;
        const int i = col_to_page(c);
        if (i < 0 || i >= (int)s_pages.size()) continue;
        const Page& pg = s_pages[i];
        lv_area_t a;
        if (pg.scene == ui::Scene::Bots) {
            if (!worn_area(i, pose_for(i), &a)) continue;
            lv_area_move(&a, c * W - x, 0);
        } else {
            // Before scrolling hides what the scene wore, clear its last position above the band.
            // Unlike a bot pose, avatar_at already gave us screen coordinates.
            if (s_scrolling || i != s_page || !pg.custom || !pg.custom->swipe_half_height || s_face_now.r <= 0 ||
                !s_wear || !s_wear->area || !worn_look() || !s_wear->area(scene_face(i, pg.av, s_face_now), &a)) continue;
        }
        h.a[h.n++] = a;
    }
    return h;
}
void scroll_band() {
    s_band_x = lv_obj_get_scroll_x(s_tv);
    s_band_now = rows_at(s_band_x);
    s_band_was = s_band_now;
    if (s_dirty_valid) s_band_was.add(s_dirty_prev.y1, s_dirty_prev.y2);
    s_tops_now = s_tops_was = tops_at(s_band_x);
}
void clip_full_swipe_area(lv_area_t* a) {
    if (!a || a->y1 > 0 || a->y2 < H - 1) return;  // not the whole height: as asked
    const int x = lv_obj_get_scroll_x(s_tv);
    if (x != s_band_x) {
        s_band_was = s_band_now;
        s_band_now = rows_at(x);
        s_tops_was = s_tops_now;
        s_tops_now = tops_at(x);
        s_band_x = x;
    }
    Rows r = s_band_now;
    r.add(s_band_was);
    if (r.y2 < r.y1) return;
    a->y1 = std::clamp(r.y1 - 2, 0, H - 1) & ~1;  // the panel's windows are even (board.cpp)
    a->y2 = std::clamp(r.y2 + 2, 0, H - 1) | 1;
    // Their parts above the band (asked for here, they come back through this callback, and pass as they are).
    const int top = a->y1;
    for (const Tops* hs : {&s_tops_now, &s_tops_was})
        for (int i = 0; i < hs->n; i++) {
            lv_area_t h = hs->a[i];
            h.x1 = std::max<int32_t>(h.x1 - 2, 0) & ~1, h.x2 = std::min<int32_t>(h.x2 + 2, W - 1) | 1;
            h.y1 = std::max<int32_t>(h.y1 - 2, 0) & ~1, h.y2 = std::min<int32_t>(h.y2, top - 1);
            if (h.x2 > h.x1 && h.y2 > h.y1) lv_obj_invalidate_area(s_tv, &h);
        }
}
void scroll_band_cb(lv_event_t* e) {
    if (s_building) return;
    if (!s_scrolling || s_notice || shade::shown() || wizard::shown() || tutorial::shown()) return;
    if (ext::full_swipe_repaint()) return;
    clip_full_swipe_area((lv_area_t*)lv_event_get_param(e));
}

// Only the bodies of the page on screen and of the AROUND ones on each side stay (shape and colour, as the pages
// draw them): the others' memory goes back, and their page makes them again when it comes. Kept for every page
// looked at until the next roster, they added up, 112 KB a bot without a picture: after three pages a call had no
// memory to start (2026-12-03). From the UI's task, and not while it draws.
constexpr int AROUND = 2;  // as far as ready_neighbours() prepares
void keep_near() {
    const int n = (int)s_pages.size();
    std::vector<int> nearby;
    if (n > 0) {
        for (int d = -AROUND; d <= AROUND; d++) {
            const int i = has_wrap() ? ((s_page + d) % n + n) % n : s_page + d;
            if (i < 0 || i >= n) continue;
            if (std::find(nearby.begin(), nearby.end(), i) == nearby.end()) nearby.push_back(i);
        }
    }
    std::vector<std::pair<Shape, uint32_t>> grok_bodies;
    std::vector<std::pair<const ext::PageRenderer*, std::vector<std::pair<Shape, uint32_t>>>> custom_bodies;
    for (int i : nearby) {
        const Page& pg = s_pages[i];
        if (pg.scene != ui::Scene::Bots) continue;
        if (const ext::PageRenderer* r = page_renderer(i)) {
            if (!r->keep) continue;
            auto it = std::find_if(custom_bodies.begin(), custom_bodies.end(),
                                   [r](const auto& p) { return p.first == r; });
            if (it == custom_bodies.end()) {
                custom_bodies.push_back({r, {}});
                it = std::prev(custom_bodies.end());
            }
            for (const Member& m : pg.members) it->second.push_back({m.shape, m.color});
        } else {
            for (const Member& m : pg.members) grok_bodies.push_back({m.shape, m.color});
        }
    }
    shapes::keep(grok_bodies);
    std::vector<const ext::PageRenderer*> next_kept;
    for (const auto& [r, bodies] : custom_bodies) {
        r->keep(bodies.data(), bodies.size());
        next_kept.push_back(r);
    }
    for (const ext::PageRenderer* r : s_kept_renderers) {
        if (std::find(next_kept.begin(), next_kept.end(), r) == next_kept.end() && r && r->keep)
            r->keep(nullptr, 0);
    }
    s_kept_renderers = std::move(next_kept);
}

// A custom avatar's body is drawn from its outline the first time its page shows: that was a hitch at the start of
// every first swipe to an agent. The two pages each side of this one get theirs while this one rests, one a tick
// (the next first: the way most swipes go). Also keep the immediate left/right pages' posed buffers warm so the first
// frame of a swipe doesn't stall resampling the incoming avatar.
// A page's face in the pose a swipe will show it in, made now if it isn't: the clock of the faces' motion has
// stopped (anim_tick), and the pose kept ready for a page next to the one on screen (ready_neighbours) is of an
// earlier moment, a little turned from this one. Remade in the swipe's first frame that shows it, it held that frame
// back 10 ms, which the panel's scan showed as a tear in the top of the faces.
void pose_for_swipe(int i) {
    if (i < 0 || i >= (int)s_pages.size() || i == s_page) return;
    const Page& pg = s_pages[i];
    if (pg.scene != ui::Scene::Bots || pg.members.size() != 1 || page_renderer(i)) return;
    const Member& m = pg.members[0];
    if (photos::get(m.agent)) return;  // a photo isn't turned: its pose is the one kept
    const lv_image_dsc_t* src = shapes::body(m.shape, m.color);
    if (!src) return;
    const Pose p = pose_for(i);
    if (p.think > 0.001f) return;
    const int pvx = shapes::IMG_SIZE / 2, pvy = shapes::IMG_SIZE / 2;
    const float k = p.size * shapes::span(m.shape) / shapes::IMG_SIZE;
    const float rot = m.tilt + p.tilt + std::sin(idle_t() * 2 * PI / 5.3f) * 1.8f;  // draw_single's
    int ox, oy;
    posed::get((uint32_t)i * 2, src, k, k, rot, pvx, pvy, &ox, &oy, true);
}

void ready_neighbours() {
    const int n = (int)s_pages.size();
    if (n < 2) return;
    for (int d : {1, -1, 2, -2}) {
        const int i = has_wrap() ? ((s_page + d) % n + n) % n : s_page + d;
        if (i < 0 || i >= n || i == s_page) continue;
        const ext::PageRenderer* r = page_renderer(i);
        if (!r || !r->prepare || s_pages[i].members.empty()) continue;
        const Member& m = s_pages[i].members.back();
        if (!photos::get(m.agent) && r->prepare(m.shape, m.color)) return;
    }
    if (cur_scene() != ui::Scene::Bots || s_dimmed || s_call_live || s_layout != ui::Layout::Brief) return;
    const float t = idle_t();
    for (int d : {1, -1}) {
        const int i = has_wrap() ? ((s_page + d) % n + n) % n : s_page + d;
        if (i < 0 || i >= n || i == s_page) continue;
        const Page& pg = s_pages[i];
        if (pg.scene != ui::Scene::Bots || pg.members.size() != 1 || page_renderer(i)) continue;
        const Member& m = pg.members[0];
        const lv_image_dsc_t* ph = photos::get(m.agent);
        const lv_image_dsc_t* src = ph ? ph : shapes::body(m.shape, m.color);
        if (!src) continue;
        const uint32_t slot = (uint32_t)(i * 2);
        const bool opaque = !ph;
        if (posed::warm(slot, src, opaque)) continue;
        const Pose p = pose_for(i);
        const int sz = ph ? (int)ph->header.w : shapes::IMG_SIZE;
        const float k = ph ? p.size * PHOTO_K / sz : p.size * shapes::span(m.shape) / sz;
        const float rot = ph ? 0.0f : m.tilt + std::sin(t * 2 * PI / 5.3f) * 1.8f;
        int ox, oy;
        posed::get(slot, src, k, k, rot, sz / 2, sz / 2, &ox, &oy, opaque);
        return;  // at most one pose built per idle tick
    }
    // And what an extension puts on their faces, which may be slow to draw the first time: one thing a tick.
    if (s_wear && s_wear->ready && worn_look())
        for (int d : {1, -1}) {
            const int i = has_wrap() ? ((s_page + d) % n + n) % n : s_page + d;
            if (i < 0 || i >= n || i == s_page || s_pages[i].scene != ui::Scene::Bots) continue;
            ext::WornFace f;
            if (worn_face(i, pose_for(i), &f) && s_wear->ready(f)) return;
        }
}

// The pages have come to rest.
void pages_settled() {
    anim_tick();  // the clock goes on from now
    s_scrolling = false;
    board::set_scrolling(false);
    // On normal bot pages, scroll_band_cb only clipped s_tv repaints; status::tick(), show_page_hint(), and
    // apply_visibility() repaint their own bands without forcing a 24-strip full-screen frame.
    if (cur_scene() != ui::Scene::Bots || s_notice || shade::shown() || wizard::shown() || tutorial::shown())
        lv_obj_invalidate(lv_screen_active());
    else invalidate_avatar();
    lv_obj_t* t = lv_tileview_get_tile_active(s_tv);
    const int col = t ? (int)(intptr_t)lv_obj_get_user_data(t) : tile_col(s_page);
    const int idx = col_to_page(col);
    if (has_wrap() && col != tile_col(idx)) {
        // Landed on a wrap-around clone tile at either end: jump silently to the matching primary column.
        s_building = true;
        lv_tileview_set_tile_by_index(s_tv, tile_col(idx), 0, LV_ANIM_OFF);
        s_building = false;
    }
    if (idx != s_page) {
        const ui::Scene prev_scene = cur_scene();
        const ui::CustomScene* prev_custom = cur_custom();
        s_page = idx;
        if (cur_scene() != prev_scene || cur_custom() != prev_custom) {
            drop_pull();
            shade::close(false);
        }
        leave_unused_customs(cur_custom());
        prime_custom(s_page);
        sync_custom_timer();
        keep_near();
        reset_anim();
        s_h = HudState{};
        s_want_pill = s_want_you = false;
        s_status_text.clear();
        show_status();
        if (s_cb.on_page) s_cb.on_page(idx);
        if (s_bot && s_bot->settled) s_bot->settled(idx);
    } else {
        leave_unused_customs(cur_custom());
    }
    apply_visibility();
    show_page_hint();
}

void tv_event_cb(lv_event_t* e) {
    if (s_building) return;  // build() is cleaning the tileview: its pages are gone
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_THROW_BEGIN) {
        // The finger lifted mid-drag. LVGL turns the page only past half the screen (233 px) or on a flick it
        // predicts from the last few touch readings, and this panel tends to report the finger standing still just
        // before it lifts: a short, normal swipe snapped back and took several tries. Decide here from the
        // distance alone: past ui::SWIPE_PX the next page, short of it this one again. A conversation that began
        // under the finger stays on its page.
        const int cur_col = tile_col(s_page);
        const int drag = lv_obj_get_scroll_x(s_tv) - cur_col * W;
        int to = drag >= ui::SWIPE_PX ? cur_col + 1 : drag <= -ui::SWIPE_PX ? cur_col - 1 : cur_col;
        if (s_call_live || to < 0 || to >= tile_count()) to = cur_col;
        lv_indev_reset(lv_indev_active(), s_tv);  // no throw or snap back from LVGL
        lv_tileview_set_tile_by_index(s_tv, to, 0, LV_ANIM_ON);
        if (!drag) pages_settled();  // where it stood already: nothing scrolls, so nothing says the scroll ended
    } else if (code == LV_EVENT_SCROLL_BEGIN) {
        if (lv_anim_t* a = (lv_anim_t*)lv_event_get_param(e)) {
            if (a->duration > 260) lv_anim_set_duration(a, 260);
        }
        anim_tick();  // the clock up to here, then it stands
        if (!s_scrolling) s_press_held = s_press_drawn;  // and the squeeze of the press that became this swipe
        s_pressing = false;
        s_press_from = 0;
        s_press_at = 0;
        // apply_visibility hides the hint after clipping below. Otherwise LVGL can discard its bottom
        // band as already covered by the pending full-height repaint, which we then shrink.
        s_page_hint_on = false;
        if (tile_count() >= 2) {
            const int cur_col = tile_col(s_page);
            if (cur_col > 0) prime_custom(col_to_page(cur_col - 1), col_av(cur_col - 1));
            if (cur_col + 1 < tile_count()) prime_custom(col_to_page(cur_col + 1), col_av(cur_col + 1));
            // The face this swipe brings in, in its pose before the first frame (pose_for_swipe). Not the other
            // one, and not again as the finger lets go and the pages run on: each is 15 ms.
            lv_point_t v = {0, 0};
            if (lv_indev_t* in = lv_indev_active(); in && !s_scrolling) lv_indev_get_vect(in, &v);
            if (cur_col > 0 && v.x > 0) pose_for_swipe(col_to_page(cur_col - 1));
            if (cur_col + 1 < tile_count() && v.x < 0) pose_for_swipe(col_to_page(cur_col + 1));
        }
        scroll_band();
        s_scrolling = true;
        board::set_scrolling(true);
        // LVGL removes LV_STATE_PRESSED from the active tile right before firing LV_EVENT_SCROLL_BEGIN, which
        // queues a full-height (0..H-1) invalidation while s_scrolling is still false. Clip any pending full-height
        // area now so the first frame of a swipe stays inside the scroll band.
        if (s_hold_drawn >= 0) {
            // A hold became a swipe. Erase the ring out to the bezel once and restore the tab now.
            hold_tick();
            const int r = (int)(paint::HOLD_RING_R + paint::HOLD_RING_W / 2) + 1;
            const lv_area_t ring = {W / 2 - r, H / 2 - r, W / 2 + r, H / 2 + r};
            lv_obj_invalidate_area(s_tv, &ring);
        } else if (!s_notice && !shade::shown() && !wizard::shown() && !tutorial::shown() && !ext::full_swipe_repaint()) {
            if (lv_display_t* d = lv_display_get_default()) {
                for (uint32_t i = 0; i < d->inv_p; i++) {
                    if (!d->inv_area_joined[i]) clip_full_swipe_area(&d->inv_areas[i]);
                }
            }
        }
        apply_visibility();
    } else if (code == LV_EVENT_SCROLL_END) {
        pages_settled();
    }
}

void style_plain(lv_obj_t* o) {
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* make_label(lv_obj_t* parent, const lv_font_t* font, uint32_t color) {
    lv_obj_t* l = lv_label_create(parent);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

// Whether a label's words, where it is now, stay inside the round screen in font f (hidden: nothing to see).
bool label_fits(lv_obj_t* l, const lv_font_t* f) {
    if (!l || lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN)) return true;
    lv_area_t c;
    lv_obj_get_coords(l, &c);
    // As wide as its words: they break only where they say so.
    const bool own = lv_obj_get_style_width(l, LV_PART_MAIN) == LV_SIZE_CONTENT;
    return paint::fits_round(lv_label_get_text(l), f, own ? (float)(2 * W) : (float)lv_obj_get_content_width(l),
                             (c.x1 + c.x2 + 1) / 2.0f, (float)c.y1, FIT_INSET,
                             lv_obj_get_style_text_line_space(l, LV_PART_MAIN));
}

// A notice's words (its title, the line under it or its QR, and the hint under that) as big as the text size asks, or
// a size smaller, down to Smaller's, while the round screen hasn't the room for them where the notice puts them: a QR
// leaves little above and under it. The setup mode's mark beside the title has to fit too. Too big even at Smaller's,
// its rows close up to half their gap.
void notice_fit() {
    if (!s_notice || !(s_notice_title || s_notice_body || s_notice_hint)) return;  // the steps draw their own
    for (int step = paint::text_size(); step >= -1; step--) {
        const lv_font_t* f = paint::text_font(std::max(step, 0));
        for (lv_obj_t* l : {s_notice_title, s_notice_body, s_notice_hint})
            if (l) lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_pad_row(s_notice, step < 0 ? s_notice_pad / 2 : s_notice_pad, 0);
        if (step < 0) return;
        lv_obj_update_layout(s_notice);
        bool mark = true;
        if (s_notice_mark) {
            lv_area_t c;
            lv_obj_get_coords(s_notice_mark, &c);
            const float r = (c.x2 - c.x1 + 1) / 2.0f;
            mark = std::hypot((c.x1 + c.x2 + 1) / 2.0f - paint::CX, (c.y1 + c.y2 + 1) / 2.0f - paint::CY) + r <=
                   W / 2.0f - FIT_INSET;
        }
        if (mark && label_fits(s_notice_title, f) && label_fits(s_notice_body, f) && label_fits(s_notice_hint, f)) return;
    }
}

void notice_event_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SHORT_CLICKED && s_cb.on_tap) s_cb.on_tap();
    // Shown only while a finger is on the screen (e.g. the setup password for a laptop that can't scan).
    if (s_notice_reveal.empty() || !s_notice_body) return;
    const bool held = code == LV_EVENT_LONG_PRESSED;
    if (!held && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    lv_label_set_text(s_notice_body, held ? s_notice_reveal.c_str() : s_notice_text.c_str());
    if (s_notice_hint) lv_obj_set_flag(s_notice_hint, LV_OBJ_FLAG_HIDDEN, held);
    notice_fit();
}

constexpr int NOTICE_QR = 240;

// A question's No and Yes (show_question): paint's answers, drawn in their own object, which the flex column places.
// The press and the lift on the same one answer it; anywhere else, nothing. The one pressed shows as pressed while the
// finger stays on it (s_answer_lit).
int s_answer_down = -1, s_answer_lit = -1;
lv_point_t answers_mid(lv_obj_t* o) {
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    return {(a.x1 + a.x2 + 1) / 2, (a.y1 + a.y2 + 1) / 2};
}
void answers_draw(lv_event_t* e) {
    paint::Painter p{lv_event_get_layer(e)};
    const lv_point_t m = answers_mid(lv_event_get_target_obj(e));
    p.answers(m.x, m.y, paint::VIOLET, {}, s_answer_lit);
}
void answers_touch(lv_event_t* e) {
    lv_point_t pt{};
    lv_indev_get_point(lv_indev_active(), &pt);
    const lv_point_t m = answers_mid((lv_obj_t*)lv_event_get_user_data(e));
    const int k = paint::answer_at(m.x, m.y, pt);
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) s_answer_down = k;
    // Lit while the finger is on the one it pressed; the lift (RELEASED comes before SHORT_CLICKED) puts it out.
    const int lit = code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ? (k == s_answer_down ? k : -1) : -1;
    if (lit != s_answer_lit) {
        s_answer_lit = lit;
        lv_obj_invalidate((lv_obj_t*)lv_event_get_user_data(e));
    }
    if (code != LV_EVENT_SHORT_CLICKED) return;
    if (k >= 0 && k == s_answer_down && s_cb.on_answer) s_cb.on_answer(k == 1);
    s_answer_down = -1;
}

// ---- the steps (show_steps): a notice drawn as a ring ----
// In parts of the screen's width: the ring's middle at a radius of 0.41, its stroke 0.05, and 0.10 along the ring
// between two segments, with round ends.
constexpr float STEPS_R = 191, STEPS_W = 22, STEPS_GAP = 14;  // the gap in degrees
constexpr uint32_t STEPS_DONE = 0x5CF2C6, STEPS_NOW = 0x9B7CFF, STEPS_TODO = 0x2A2836;
constexpr uint32_t STEPS_BREATH_MS = 2400;  // one breath of the current segment
ui::Steps s_steps;
lv_timer_t* s_steps_timer = nullptr;
int s_steps_opa = 255;  // the current segment's, as last drawn
constexpr float STEPS_WIFI_Y = 138, STEPS_WIFI = 56;  // the Wi-Fi symbol (Steps::wifi): its middle and its size
int s_steps_fan = -1;   // its fan while connecting, as last drawn

// Segment i of n, clockwise from the top.
float steps_a0(int i, int n) { return 270 + 360.0f * i / n + STEPS_GAP / 2; }
float steps_a1(int i, int n) { return 270 + 360.0f * (i + 1) / n - STEPS_GAP / 2; }

int steps_breath() {
    if (s_still || s_steps.still || s_steps.progress >= 0) return 255;
    const float t = (lv_tick_get() % STEPS_BREATH_MS) / (float)STEPS_BREATH_MS;
    return 110 + (int)(145 * (0.5f - 0.5f * std::cos(t * 2 * paint::PI)));
}

void steps_draw(lv_event_t* e) {
    paint::Painter p{lv_event_get_layer(e)};
    const int n = std::max(1, s_steps.total);
    for (int i = 0; i < n; i++) {
        const int step = i + 1;
        const uint32_t c = step < s_steps.current ? STEPS_DONE : step == s_steps.current ? STEPS_NOW : STEPS_TODO;
        const float a0 = steps_a0(i, n), a1 = steps_a1(i, n);
        if (step == s_steps.current && s_steps.progress >= 0) {  // lit as far as it is
            p.arc(paint::CX, paint::CY, STEPS_R, STEPS_W, a0, a1, STEPS_TODO, 255);
            const float lit = (a1 - a0) * std::min(s_steps.progress, 100) / 100;
            if (lit > 0) p.arc(paint::CX, paint::CY, STEPS_R, STEPS_W, a0, a0 + lit, c, 255);
            continue;
        }
        p.arc(paint::CX, paint::CY, STEPS_R, STEPS_W, a0, a1, c, step == s_steps.current ? s_steps_opa : 255);
    }
    if (s_steps.wifi) {
        const ui::Wifi w = *s_steps.wifi;
        const bool joined = w == ui::Wifi::Weak || w == ui::Wifi::Fair || w == ui::Wifi::Good;
        p.wifi(paint::CX, STEPS_WIFI_Y, STEPS_WIFI, status::fan(w), joined ? STEPS_DONE : 0xF2F0F8, 255, status::fan_t());
    }
    // A path of one step has nothing to count: its ring says how far it is, and so does this line.
    const std::string count = s_steps.total > 1 ? std::to_string(s_steps.current) + " of " + std::to_string(s_steps.total)
                            : s_steps.progress >= 0 ? std::to_string(std::min(s_steps.progress, 100)) + "%" : "";
    p.text(paint::CX, 192, count.c_str(), 0x9C98B0);
    p.text(paint::CX, 238, paint::fit(p, s_steps.name, 300, &font_rsvp_38).c_str(), 0xF2F0F8, &font_rsvp_38);
    // Bright enough to read and compare: the label is what the page asks the person to find on the puck.
    p.text(paint::CX, 288, paint::fit(p, s_steps.label, 300).c_str(), 0xB4B0C8);
}

// The current segment's box, drawn again.
void steps_invalidate_current() {
    if (!s_notice || s_steps.current < 1 || s_steps.current > s_steps.total) return;
    const int i = s_steps.current - 1, n = s_steps.total;
    float x0 = paint::W, y0 = paint::H, x1 = 0, y1 = 0;
    for (int k = 0; k <= 16; k++) {
        const float a = (steps_a0(i, n) + (steps_a1(i, n) - steps_a0(i, n)) * k / 16) * paint::PI / 180;
        const float x = paint::CX + STEPS_R * std::cos(a), y = paint::CY + STEPS_R * std::sin(a);
        x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    }
    const int m = (int)(STEPS_W / 2) + 3;  // the stroke and its round ends
    lv_area_t a = {(int32_t)x0 - m, (int32_t)y0 - m, (int32_t)x1 + m, (int32_t)y1 + m};
    lv_obj_invalidate_area(s_notice, &a);
}

// Only the breathing segment's box is drawn again.
void steps_breathe(lv_timer_t*) {
    if (s_notice && s_steps.wifi == ui::Wifi::Connecting) {  // and the symbol's box, as its fan fills
        const int fan = (int)(status::fan_t() * 4);
        if (fan != s_steps_fan) {
            s_steps_fan = fan;
            const int r = (int)(STEPS_WIFI / 2) + 6;
            lv_area_t a = {(int32_t)paint::CX - r, (int32_t)STEPS_WIFI_Y - r, (int32_t)paint::CX + r, (int32_t)STEPS_WIFI_Y + r};
            lv_obj_invalidate_area(s_notice, &a);
        }
    }
    const int opa = steps_breath();
    if (std::abs(opa - s_steps_opa) < 4) return;
    s_steps_opa = opa;
    steps_invalidate_current();
}

void steps_deleted(lv_event_t*) {
    if (s_steps_timer) lv_timer_delete(s_steps_timer);
    s_steps_timer = nullptr;
}

// ---- the LED ring of a board without a screen (ring.h): what ui holds, as ring::State, on board::set_leds ----
ring::Dot s_ring_dot = ring::Dot::Ready;  // set_ring_dot
ring::Blink s_ring_blink = ring::Blink::None;
uint32_t s_ring_blink_at = 0;
bool s_ring_connecting = false;                         // set_ring_connecting
bool s_ring_starting = true;                            // until the app first tells the levels, or anything shows
bool s_ring_talking = false;                            // a conversation was on at the last frame
uint32_t s_ring_ended_at = 0;                           // the last one ended then (0: long ago)
ui::Wifi s_ring_wifi = ui::Wifi::None;                  // the levels' Wi-Fi at the last frame
ring::Notice s_notice_kind = ring::Notice::None;        // what the notice up is, for its look
bool s_ring_forced = false;                             // ring_force
ring::State s_ring_force;
bool s_ring_raw = false;                                // ring_force_leds
uint32_t s_ring_raw_leds[board::LED_COUNT] = {};

uint32_t ring_now() {
    const uint32_t t = lv_tick_get();
    return t ? t : 1;  // 0 is "never" in ring::State
}

void ring_leds_tick() {
    if constexpr (board::HAS_SCREEN) return;
    const uint32_t now = ring_now();
    uint32_t leds[board::LED_COUNT];
    if (s_ring_raw) return board::set_leds(s_ring_raw_leds, board::LED_COUNT);
    if (s_ring_forced) {
        ring::frame(s_ring_force, now, leds, board::LED_COUNT);
        board::set_leds(leds, board::LED_COUNT);
        return;
    }
    // The moments ui sees for itself: Wi-Fi joined after joining or losing it (two green blinks), a conversation's end.
    const ui::Wifi wifi = status::levels().wifi;
    const bool joined = wifi == ui::Wifi::Weak || wifi == ui::Wifi::Fair || wifi == ui::Wifi::Good;
    if (joined && (s_ring_wifi == ui::Wifi::Connecting || s_ring_wifi == ui::Wifi::Lost)) {
        s_ring_blink = ring::Blink::Ok;
        s_ring_blink_at = now;
    }
    s_ring_wifi = wifi;
    const bool talking = s_call_live || s_ring_connecting || s_face != ui::Face::Idle;
    if (s_ring_talking && !talking) s_ring_ended_at = now;
    s_ring_talking = talking;
    if (s_ring_starting && (status::levels_set() || s_notice || talking)) s_ring_starting = false;
    // Long over: forgotten, so the clock's wrap never brings them back.
    if (s_ring_blink != ring::Blink::None && now - s_ring_blink_at > 2000) s_ring_blink = ring::Blink::None;
    if (s_ring_ended_at && now - s_ring_ended_at > 2000) s_ring_ended_at = 0;

    ring::State s;
    s.face = s_face == ui::Face::Speak && audio::playback_held() ? ui::Face::Listen : s_face;
    s.call = s_call_live;
    s.connecting = s_ring_connecting;
    s.muted = s_mic_off;
    s.send = sending() ? s_send : -1;
    static ring::MicPulse pulse;
    s.mic = pulse.update(talking && !s.muted && audio::capturing() ? audio::mic_level() : -1, now);
    s.out = audio::out_level();
    s.ended_at = s_ring_ended_at;
    s.hang_hold = s_call_hold;
    s.setup_hold = s_boot_hold_p;
    s.starting = s_ring_starting;
    s.notice = s_notice ? s_notice_kind : ring::Notice::None;
    s.steps = s_notice && s_steps_timer ? &s_steps : nullptr;
    s.wifi = wifi;
    s.dot = s_ring_dot;
    s.blink = s_ring_blink;
    s.blink_at = s_ring_blink_at;
    ring::frame(s, now, leds, board::LED_COUNT);
    board::set_leds(leds, board::LED_COUNT);
}

}  // namespace

namespace ui {

Face face() { return s_face; }
const CustomScene* custom_scene() { return cur_custom(); }
const CustomScene* disc_scene() {
    const CustomScene* c = cur_custom();
    return c && c->disc_r ? c : nullptr;
}
bool tab_home() { return !cur_jarvis(); }

// For the cable's moment (charge.h): the face it strikes, without the shake (the bot page's, the HUD's core, or where
// the provider's scene says its middle is), and whether it may show.
Spot avatar_spot() {
    if (cur_jarvis()) return {(float)HUD_CX, (float)HUD_CY, HUD_CORE_R, HUD_PAL[0].ring};
    if (const CustomScene* c = cur_custom()) {
        const float r = c->avatar_r > 0 ? c->avatar_r : c->disc_r > 0 ? c->disc_r : 120;
        return {(float)c->avatar_x, (float)c->avatar_y, r, c->accent ? c->accent : paint::VIOLET};
    }
    if (s_page >= (int)s_pages.size()) return {(float)W / 2, (float)H / 2, 100, paint::VIOLET};
    const Pose p = pose_for(s_page);
    const charge::Fx f = charge::fx();
    return {p.cx - f.dx, p.cy - f.dy, p.size * 0.5f / (1 + f.grow), s_pages[s_page].color};
}
bool home_clear() {
    return !s_dimmed && !s_call_live && !s_scrolling && !shade::shown() && !wizard::shown() && !tutorial::shown() &&
           !lock_shown();
}
bool home_quiet() {
    return !s_still && !s_call_live && !s_scrolling && !shade::shown() && !wizard::shown() && !tutorial::shown() &&
           !lock_shown() && !s_notice && !s_standby && cur_scene() == ui::Scene::Bots && s_face == ui::Face::Idle &&
           s_layout == ui::Layout::Brief && s_page < (int)s_pages.size() && !charge::moving();
}
bool screen_dimmed() { return s_dimmed; }
bool pages_moving() { return s_scrolling; }
bool hint_shown() { return s_want_status; }
bool mic_off() { return s_mic_off; }
bool in_conversation() { return s_call_live; }
std::string pressed() {
    if (const char* b = shade::pressed()) return b;
    if (const int a = wizard::pressed(); a >= 0) return a ? "yes" : "no";
    if (s_answer_lit >= 0) return s_answer_lit ? "yes" : "no";
    return s_pressing ? "face" : "";
}
const Callbacks& callbacks() { return s_cb; }
void panel_changed() {
    pages_follow();
    apply_visibility();
}
std::string hud_letters(const std::string& s) { return hud_text(s); }
void caption_changed() { show_status(); }

void set_covered(lv_event_t* e) {
    auto* info = static_cast<lv_cover_check_info_t*>(lv_event_get_param(e));
    if (info->res != LV_COVER_RES_MASKED) info->res = LV_COVER_RES_COVER;  // masked: the corners clipped, LVGL's call
}

PullIs pull_judge(int y0, int dx, int dy) {
    // A thumb's swipe down arcs: only one more sideways than down is a sideways swipe (as LVGL takes it, for the bots).
    if (y0 >= PULL_BAND || dy <= -PULL_START || (std::abs(dx) >= PULL_START && std::abs(dx) > dy)) return PullIs::No;
    return dy >= PULL_START && dy > std::abs(dx) ? PullIs::Yes : PullIs::Maybe;
}

float pull_follow(int dy) {
    if (ui::tab_home()) status::tab_pull(std::clamp((float)dy, 0.0f, TAB_STRETCH));
    const float open = pull_open(dy);
    shade::follow(open);
    return open;
}

void clear_overlays() {
    drop_pull();
    shade::close(false);
    wizard::close();
    tutorial::end();
    hide_assistants();
}

bool overlay_shown() { return shade::shown() || wizard::shown() || tutorial::shown(); }
bool hold_ring_shown() { return s_boot_hold_drawn >= 0 || s_hold_drawn >= 0; }

void set_reply_stop(bool on) {
    if (on == s_reply_stop_on) return;
    s_reply_stop_on = on;
    refresh_reply_stop();
}

bool screen_free() {
    return !shade::shown() && !wizard::shown() && !tutorial::shown() && !s_notice && !lock_shown() &&
           !s_scrolling;
}

void draw_face(lv_layer_t* layer, int idx, float cx, float cy, float size, lv_opa_t opa) {
    if (idx < 0 || idx >= (int)s_pages.size()) return;
    if (s_pages[idx].scene != ui::Scene::Bots || s_pages[idx].members.empty()) return;
    const Member& m = s_pages[idx].members.back();
    if (const ext::PageRenderer* cr = page_renderer(idx); cr && cr->draw) {
        ext::PagePose q{};
        q.cx = cx;
        q.cy = cy;
        q.size = size;
        q.send = -1;
        q.face = ui::Face::Idle;
        q.w[0] = 1;
        q.still = true;
        cr->draw(layer, m.shape, m.color, photos::get(m.agent), q, opa);
        return;
    }
    if (photos::get(m.agent)) draw_ring(layer, m.color, cx, cy, size, 0, idle_t(), opa);
    draw_body(layer, m, cx, cy, size, m.tilt, opa);
    draw_eyes(layer, m, cx, cy, size, m.tilt, 0, 0, 0, opa);
}

uint32_t page_color() { return s_page < (int)s_pages.size() ? s_pages[s_page].color : ORP_COLOR; }
float face_y() { return is_group(s_page) ? GROUP_CY : BRIEF_CY; }

void nudge_pages(float px) {
    if (!s_scrolling) lv_obj_scroll_to_x(s_tv, tile_col(s_page) * W + (int32_t)lroundf(px), LV_ANIM_OFF);
}

void init(const Callbacks& cb) {
    s_cb = cb;
    // Press and hold (the settings), for every touch input (the puck's; the simulator's mouse and script).
    for (lv_indev_t* i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
        lv_indev_set_long_press_time(i, HOLD_MS);
    lv_obj_t* scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    s_tv = lv_tileview_create(scr);
    lv_obj_set_size(s_tv, W, H);
    lv_obj_set_style_bg_opa(s_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tv, tv_event_cb, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_add_event_cb(s_tv, tv_event_cb, LV_EVENT_SCROLL_END, nullptr);
    lv_obj_add_event_cb(s_tv, tv_event_cb, LV_EVENT_SCROLL_THROW_BEGIN, nullptr);

    s_page_hint = lv_obj_create(scr);
    style_plain(s_page_hint);
    lv_obj_set_size(s_page_hint, W, H - PAGE_HINT_TOP);
    lv_obj_set_pos(s_page_hint, 0, PAGE_HINT_TOP);
    lv_obj_add_flag(s_page_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_page_hint, page_hint_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);

    const lv_font_t* ui_font = paint::text_font();
    const int ui_lh = paint::text_line_h(ui_font);
    s_status = make_label(scr, ui_font, 0xD0D0D0);
    lv_obj_set_width(s_status, STATUS_W);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, STATUS_Y - ui_lh / 2);

    // What you said: centred across the top, up to two lines.
    s_you = make_label(scr, ui_font, 0x9A9A9A);
    lv_label_set_text(s_you, "You");
    lv_obj_align(s_you, LV_ALIGN_TOP_MID, 0, 58);
    s_you_text = make_label(scr, ui_font, 0xFFFFFF);
    lv_obj_set_width(s_you_text, 330);
    lv_obj_set_style_text_align(s_you_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_you_text, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(s_you_text, 2 * ui_lh + 8);
    lv_obj_align(s_you_text, LV_ALIGN_TOP_MID, 0, 58 + ui_lh + 4);

    s_wave = lv_obj_create(scr);
    style_plain(s_wave);
    lv_obj_set_size(s_wave, WAVE_W, WAVE_H);
    lv_obj_set_pos(s_wave, WAVE_X, (int)CONVO_CY - WAVE_H / 2);
    lv_obj_add_event_cb(s_wave, wave_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);

    s_pill = lv_obj_create(scr);
    lv_obj_remove_style_all(s_pill);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_pill, PILL_W, PILL_H);
    lv_obj_set_style_radius(s_pill, PILL_H / 2, 0);
    lv_obj_set_style_bg_color(s_pill, hex(0x141414), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pill, hex(0x3A3A3A), 0);
    lv_obj_set_style_border_width(s_pill, 2, 0);
    lv_obj_set_style_clip_corner(s_pill, true, 0);
    s_pre = make_label(s_pill, &font_rsvp_38, 0xFFFFFF);
    s_orp = make_label(s_pill, &font_rsvp_38, ORP_COLOR);
    s_post = make_label(s_pill, &font_rsvp_38, 0xFFFFFF);

    for (int i = 0; i < 2; i++) {
        lv_obj_t* b = s_call_btn[i] = lv_obj_create(scr);
        style_plain(b);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
        // Half the screen under CALL_TOP (place_call), its half of the pill drawn in it.
        lv_obj_set_size(b, W / 2, H - ui::CALL_TOP);
        lv_obj_set_pos(b, i ? W / 2 : 0, ui::CALL_TOP);
        lv_obj_add_event_cb(b, call_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
        for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST, LV_EVENT_CLICKED})
            lv_obj_add_event_cb(b, call_event_cb, c, nullptr);
    }

    s_hold = lv_obj_create(scr);  // the hold's ring: over the home screens, under everything else
    style_plain(s_hold);
    lv_obj_set_size(s_hold, W, H);
    lv_obj_add_flag(s_hold, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_hold, hold_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);

    status::init(scr);    // over the home screens
    charge::init(scr);    // the cable's lightning: over them and the tab
    s_bot = ext::home_bot(), s_wear = ext::wear();
    if (s_bot && s_bot->init) s_bot->init(scr);  // what an extension makes the bot do by itself: over them too
    tutorial::init(scr);  // over them and the status
    shade::init(scr);     // over all of those: a lesson pulls it down
    wizard::init(scr);  // over all of it
    s_reply_stop = lv_obj_create(lv_layer_top());
    style_plain(s_reply_stop);
    lv_obj_set_size(s_reply_stop, REPLY_STOP_W, REPLY_STOP_H);
    lv_obj_add_flag(s_reply_stop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_reply_stop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_reply_stop, reply_stop_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST, LV_EVENT_CLICKED})
        lv_obj_add_event_cb(s_reply_stop, reply_stop_event_cb, c, nullptr);
    s_boot_hold = lv_obj_create(lv_layer_top());
    style_plain(s_boot_hold);
    lv_obj_set_size(s_boot_hold, W, H);
    lv_obj_add_flag(s_boot_hold, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_boot_hold, boot_hold_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lockscreen::init();  // on the top layer: over the notices too
    s_news_y = status::news_y();
    build();
    lv_timer_create(tick_cb, 33, nullptr);
    lv_display_add_event_cb(lv_display_get_default(), scroll_band_cb, LV_EVENT_INVALIDATE_AREA, nullptr);
}

void build(const std::vector<PageSpec>& specs, int start_page) {
    // The pages first: cleaning the tileview scrolls it back to its start, and what listens to that scroll looks at
    // the pages (rows_at), whose objects the cleaning has just deleted. Switching assistants from another bot's page
    // than the first restarted the puck there (2026-12-02).
    for (auto& pc : s_primed_customs) pc.obj = nullptr;
    s_pages.clear();
    s_pull.down = false;  // a finger on a page that goes: LVGL drops its press without a word
    s_building = true;
    lv_obj_clean(s_tv);
    s_building = false;
    posed::clear();  // the pages' ready-made poses: other bots now
    if (s_wear && s_wear->clear) s_wear->clear();  // and what an extension kept for their faces

    std::vector<PageSpec> list = specs;
    if (list.empty()) {
        PageSpec ph;
        ph.scene = Scene::Bots;
        ph.color = 0x777777;
        ph.members.push_back({Shape::Circle, 0x777777, 0.0f, ""});
        list.push_back(std::move(ph));
    }

    s_pages.reserve(list.size());
    for (const PageSpec& sp : list) {
        Page pg;
        pg.scene = sp.scene;
        pg.style = sp.style;
        pg.renderer = sp.renderer;
        pg.custom = sp.scene == Scene::Custom ? sp.custom : nullptr;
        pg.name = sp.name;
        pg.color = sp.scene == Scene::Bots && !sp.members.empty()
                       ? shapes::body_color(sp.members.back().shape, sp.color ? sp.color : sp.members.back().color)
                       : (sp.color ? sp.color : ORP_COLOR);
        pg.id = sp.id;
        for (const PageMember& pm : sp.members) {
            pg.members.push_back({pm.shape, shapes::body_color(pm.shape, pm.color), pm.tilt, pm.photo_id});
        }
        if (pg.scene == Scene::Bots && pg.members.empty()) {
            pg.members.push_back({Shape::Circle, pg.color, 0.0f, pg.id});
        }
        s_pages.push_back(std::move(pg));
    }

    const lv_dir_t dirs = has_wrap() ? (lv_dir_t)(LV_DIR_LEFT | LV_DIR_RIGHT) : LV_DIR_NONE;
    auto make_tile = [&](int col, int idx, bool clone) {
        Page& pg = s_pages[idx];
        lv_obj_t* tile = lv_tileview_add_tile(s_tv, col, 0, dirs);
        lv_obj_set_user_data(tile, (void*)(intptr_t)col);
        lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
        home_events(tile);
        lv_obj_t* av = lv_obj_create(tile);
        style_plain(av);
        lv_obj_set_size(av, W, H);
        lv_obj_set_user_data(av, (void*)(intptr_t)idx);
        if (pg.scene == Scene::Jarvis) {
            lv_obj_add_event_cb(av, hud_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
        } else if (pg.scene == Scene::Custom) {
            lv_obj_add_event_cb(av, custom_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
            lv_obj_add_event_cb(av, custom_cover_cb, LV_EVENT_COVER_CHECK, nullptr);
        } else {
            lv_obj_add_event_cb(av, avatar_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
        }
        lv_obj_t* dot = nullptr;
        if (pg.scene == Scene::Bots) {
            // Above the face (raised by the status hint that comes with it), in the bot's colour; moves with the page.
            dot = lv_obj_create(tile);
            style_plain(dot);
            lv_obj_set_size(dot, NEWS_DOT, NEWS_DOT);
            lv_obj_set_pos(dot, (W - NEWS_DOT) / 2, s_news_y - NEWS_DOT / 2);
            lv_obj_set_style_opa(dot, s_news_shown ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(dot, hex(pg.color), 0);
            if (pg.id.empty() || std::find(s_news.begin(), s_news.end(), pg.id) == s_news.end())
                lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
        }
        if (clone) {
            pg.clone_av = av;
            pg.clone_dot = dot;
        } else {
            pg.tile = tile;
            pg.av = av;
            pg.dot = dot;
        }
    };

    const int n = (int)s_pages.size();
    if (has_wrap()) {
        make_tile(0, n - 1, true);
        for (int i = 0; i < n; i++) make_tile(i + 1, i, false);
        make_tile(n + 1, 0, true);
    } else {
        make_tile(0, 0, false);
    }

    s_page = std::clamp(start_page, 0, n - 1);
    s_building = true;
    lv_tileview_set_tile_by_index(s_tv, tile_col(s_page), 0, LV_ANIM_OFF);
    s_building = false;
    leave_unused_customs(cur_custom());
    prime_custom(s_page);
    sync_custom_timer();
    keep_near();  // other bots now: the bodies of the pages before go
    reset_anim();
    s_h = HudState{};
    apply_visibility();
}

void build() {
    std::vector<PageSpec> specs;
    if (s_default_scene == Scene::Jarvis) {
        PageSpec sp;
        sp.scene = Scene::Jarvis;
        sp.name = "J.A.R.V.I.S.";
        specs.push_back(std::move(sp));
    } else if (s_default_scene == Scene::Custom) {
        PageSpec sp;
        sp.scene = Scene::Custom;
        sp.custom = s_default_custom;
        specs.push_back(std::move(sp));
    } else {
        // With no roster yet, show one grey placeholder so taps (sign in) still land.
        static const Bot placeholder = [] {
            Bot b;
            b.color = 0x777777;
            return b;
        }();
        std::vector<const Bot*> roster = bots::visible();
        if (roster.empty()) roster.push_back(&placeholder);
        const ext::PageRenderer* renderer = nullptr;
        if (s_default_style == PageStyle::Custom) {
            renderer = provider::active().page_renderer();
            if (!renderer) renderer = ext::custom_page_renderer();
        }
        for (const Bot* bp : roster) {
            const Bot& b = *bp;
            PageSpec sp;
            sp.scene = Scene::Bots;
            sp.style = s_default_style;
            sp.renderer = renderer;
            sp.name = b.name;
            sp.color = b.color;
            sp.id = b.remote_id;
            if (!b.members.empty()) {
                for (const auto& id : b.members) {
                    const Bot* m = bots::find(id);
                    if (m && sp.members.size() < 2)
                        sp.members.push_back({m->shape, m->color, m->tilt, m->remote_id});
                }
                if (sp.members.size() < 2) sp.members = {{b.shape, b.color, b.tilt, b.remote_id}};
            } else {
                sp.members.push_back({b.shape, b.color, b.tilt, b.remote_id});
            }
            specs.push_back(std::move(sp));
        }
    }
    build(specs, s_page);
}

int page() { return s_page; }
int page_count() { return (int)s_pages.size(); }

void set_news(const std::vector<std::string>& agent_ids) {
    s_news = agent_ids;
    for (auto& pg : s_pages) {
        const bool on = pg.scene == Scene::Bots && !pg.id.empty() &&
                        std::find(s_news.begin(), s_news.end(), pg.id) != s_news.end();
        for (lv_obj_t* dot : {pg.dot, pg.clone_dot}) {
            if (!dot) continue;
            if (on) lv_obj_remove_flag(dot, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void go_to(int index, bool animate) {
    const int n = (int)s_pages.size();
    if (index < 0 || index >= n) return;
    if (animate) {
        if (index == s_page) return;
        int col = tile_col(index);
        if (has_wrap() && n > 2) {
            if (s_page == 0 && index == n - 1) col = 0;
            else if (s_page == n - 1 && index == 0) col = n + 1;
        }
        prime_custom(index, col_av(col));
        lv_tileview_set_tile_by_index(s_tv, col, 0, LV_ANIM_ON);
        return;
    }
    s_building = true;
    lv_tileview_set_tile_by_index(s_tv, tile_col(index), 0, LV_ANIM_OFF);
    s_building = false;
    if (index != s_page) {
        s_page = index;
        leave_unused_customs(cur_custom());
        prime_custom(s_page);
        sync_custom_timer();
        keep_near();
        reset_anim();
        s_h = HudState{};
        apply_visibility();
    }
}

void set_jarvis(bool on) {
    set_scene(on ? Scene::Jarvis : Scene::Bots, nullptr);
}
bool jarvis() { return cur_jarvis(); }

void set_scene(Scene s, const CustomScene* custom) {
    const CustomScene* next_custom = s == Scene::Custom ? custom : nullptr;
    if (s != cur_scene() || (s == Scene::Custom && next_custom != cur_custom())) {  // another assistant's screen: its panel is another
        drop_pull();
        shade::close(false);
    }
    s_default_scene = s;
    s_default_custom = next_custom;
    if (!s_tv) return;  // before init()
    build();
}
Scene scene() { return cur_scene(); }

void set_call_open(bool open) {
    if (open == s_call_open) return;
    s_call_open = open;
    if (lv_obj_t* hud = active_hud_obj()) lv_obj_invalidate(hud);
}

// What shows of the call's controls, from what the app said (set_call_buttons, set_call_hold). The scene and the hints
// make way only for the pill the setting wants (s_call_on), not for one the top button's hold brings up for a moment.
void refresh_call() {
    const bool on = s_call_live && s_call_pill;
    const bool badge = s_call_live && s_mic_off && !s_call_pill, hang = s_call_live && !s_call_pill && s_call_hold >= 0;
    const bool changed = on != s_call_on || badge != s_call_badge || hang != s_call_hang_badge;
    if (on && !s_call_on) s_call_shown_at = lv_tick_get();
    s_call_on = on;
    s_call_badge = badge;
    s_call_hang_badge = hang;
    if (changed) place_call();
    lv_obj_invalidate(s_call_btn[0]);
    lv_obj_invalidate(s_call_btn[1]);
    if (changed) show_status();  // the buttons, and a provider's screen's hint giving them its place
}

void set_call_buttons(bool on, bool muted, bool pill) {
    const bool live_changed = on != s_call_live;
    if (live_changed && wizard::asking()) wizard::refresh();  // its question says whether a change ends a call
    s_call_live = on;
    if (live_changed && shade::shown()) shade::refresh();     // moon vs red handset
    const bool was = s_mic_off;
    s_mic_off = muted;
    if (muted != was) status::refresh();  // the tab's mic-off glyph (the HUD's MIC OFF follows its levels)
    s_call_pill = pill;
    if (!on) s_call_hold = -1;
    pages_follow();
    refresh_call();
    refresh_boot_hold();
    update_page_hint();
    ring_leds_tick();
}

void set_call_hold(float p) {
    if (p == s_call_hold) return;
    const bool held = s_call_hold >= 0;
    s_call_hold = p;
    if ((p >= 0) != held) refresh_call();  // without the pill, it shows while held
    else lv_obj_invalidate(s_call_btn[1]);
    ring_leds_tick();
}

void set_boot_hold(float p) {
    if (p == s_boot_hold_p) return;
    if (p >= 0 && s_boot_hold_p < 0) s_boot_hold_at = lv_tick_get();
    s_boot_hold_p = p;
    refresh_boot_hold();
    ring_leds_tick();
}

void set_layout(Layout l) {
    if (l == s_layout) return;
    s_layout = l;
    apply_visibility();
}
Layout layout() { return s_layout; }

void set_sending(float progress) {
    s_send = progress < 0 ? -1 : std::clamp(progress, 0.0f, 1.0f);
    ring_leds_tick();
}

void set_face(Face f) {
    if (f == s_face) return;
    s_face = f;
    if (cur_custom()) apply_visibility();  // the custom scene's hint placement
    else status::refresh();
    update_page_hint();
    s_a.next_look = 0;
    std::fill(std::begin(s_bars), std::end(s_bars), 0.0f);  // the old voice's wave doesn't trail into the new state
    lv_obj_invalidate(s_wave);
    ring_leds_tick();
}

void set_status(const std::string& text) {
    s_status_text = text;
    show_status();
}
const std::string& status() { return s_status_text; }
void avatar_at(float cx, float cy, float r) { s_face_now = {cx, cy, r}; }

void pulse() {
    s_pulse_at = lv_tick_get();
    s_pulsing = true;
}

void set_user_text(const std::string& text, bool dim) {
    s_want_you = !text.empty();
    if (s_want_you) {
        std::string q = "\xE2\x80\x9C" + text + "\xE2\x80\x9D";
        lv_label_set_text(s_you_text, q.c_str());
        lv_obj_set_style_text_opa(s_you_text, dim ? LV_OPA_30 : LV_OPA_COVER, 0);
        lv_obj_set_style_text_opa(s_you, dim ? LV_OPA_30 : LV_OPA_COVER, 0);
    }
    apply_visibility();
}

void pill_show(bool on) {
    if (on != s_want_pill) {
        s_want_pill = on;
        if (!on) set_word("");
        apply_visibility();
    }
}

void pill_word(const std::string& word) { set_word(word); }

void set_quick(const Quick& q) { shade::set(q); }
void close_panel() { shade::close(false); }


void woke(bool glance) {
    s_dimmed = false;
    if (s_custom_timer) lv_timer_resume(s_custom_timer);
    pages_follow();
    // A finger on the glass as the screen comes on is the touch that woke it (light sleep ends on a touch LVGL never
    // saw begin) or a hand holding the puck: the rest of that touch does nothing.
    for (lv_indev_t* i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) lv_indev_wait_release(i);
    lockscreen::asleep(false);
    show_standby(false);
    s_woke_at = lv_tick_get();
    if (glance) {
        status::woke();
        show_page_hint();
    }
    if (s_bot && s_bot->woke) s_bot->woke(glance);
}

void show_standby(bool on) {
    if (s_standby) lv_obj_delete(s_standby);
    s_standby = nullptr;
    if (!on) return;
    s_standby = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_standby);
    lv_obj_set_size(s_standby, W, H);
    lv_obj_set_style_bg_color(s_standby, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_standby, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(
        s_standby,
        [](lv_event_t* e) {
            paint::Painter p{lv_event_get_layer(e)};
            p.moon(paint::CX, 172, 56, paint::G1);
            p.text(paint::CX, 252, "Standby", paint::WHITE, &font_rsvp_38);
            p.text(paint::CX, 306, "Press Back/Sleep to wake", paint::G1);
        },
        LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_move_foreground(s_standby);
}

void dimmed() {
    s_dimmed = true;
    if (s_custom_timer) lv_timer_pause(s_custom_timer);
    pages_follow();
    update_page_hint();
    lockscreen::asleep(true);
    drop_pull();
    shade::close(false);
    wizard::close();
    tutorial::dimmed();
    if (s_bot && s_bot->dimmed) s_bot->dimmed();
}

void show_notice(const std::string& title, const std::string& body, const std::string& qr, const std::string& reveal,
                 bool over_lock, const std::string& hint) {
    if (s_notice) lv_obj_delete(s_notice);
    s_notice_text = body;
    s_notice_reveal = reveal;
    s_notice_kind = over_lock ? ring::Notice::Busy : ring::Notice::Setup;  // a firmware update's asks nothing
    if (!over_lock && (qr.rfind("https://", 0) == 0 || qr.rfind("http://", 0) == 0))
        s_notice_kind = ring::Notice::Page;
    s_notice = lv_obj_create(lv_layer_top());
    if (!over_lock) lockscreen::raise();  // the screen lock stays over it: it waits until the PIN
    lv_obj_remove_style_all(s_notice);
    lv_obj_set_size(s_notice, W, H);
    lv_obj_set_style_bg_color(s_notice, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_notice, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_CLICKABLE);
    for (lv_event_code_t c : {LV_EVENT_SHORT_CLICKED, LV_EVENT_LONG_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(s_notice, notice_event_cb, c, nullptr);
    lv_obj_set_flex_flow(s_notice, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_notice, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_notice_pad = 12;
    lv_obj_set_style_pad_row(s_notice, s_notice_pad, 0);

    lv_obj_t* row = s_notice;
    s_notice_mark = nullptr;
    if (title.find("the puk") != std::string::npos) {
        // Brand mark from the setup page: dark disc with a violet ring and five voice-wave bars, left of the title.
        row = lv_obj_create(s_notice);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 10, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* logo = lv_obj_create(row);
        lv_obj_remove_style_all(logo);
        lv_obj_set_size(logo, 32, 32);
        lv_obj_set_style_radius(logo, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(logo, lv_color_hex(0x0E0C17), 0);
        lv_obj_set_style_bg_opa(logo, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(logo, lv_color_hex(0x9B7CFF), 0);
        lv_obj_set_style_border_width(logo, 2, 0);
        lv_obj_set_style_border_opa(logo, LV_OPA_COVER, 0);
        lv_obj_remove_flag(logo, LV_OBJ_FLAG_CLICKABLE);
        s_notice_mark = logo;
        struct Bar { int x, h; uint32_t color; };
        for (const Bar& bar : {Bar{5, 6, 0xF2F0F8}, Bar{9, 10, 0xF2F0F8}, Bar{13, 16, 0x5CF2C6},
                               Bar{17, 10, 0xF2F0F8}, Bar{21, 6, 0xF2F0F8}}) {
            lv_obj_t* r = lv_obj_create(logo);
            lv_obj_remove_style_all(r);
            lv_obj_set_size(r, 2, bar.h);
            lv_obj_set_pos(r, bar.x, (28 - bar.h) / 2);
            lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(r, lv_color_hex(bar.color), 0);
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        }
    }
    lv_obj_t* t = make_label(row, paint::text_font(), 0xFFFFFF);
    lv_label_set_text(t, title.c_str());
    s_notice_title = t;
#if LV_USE_QRCODE
    if (!qr.empty()) {
        lv_obj_t* q = lv_qrcode_create(s_notice);
        lv_qrcode_set_size(q, NOTICE_QR);  // about 18 mm on the puck; 132 px was too small for a phone camera
        lv_qrcode_set_dark_color(q, lv_color_hex(QR_DARK));
        lv_qrcode_set_light_color(q, lv_color_hex(QR_LIGHT));
        lv_obj_set_style_border_color(q, lv_color_hex(QR_LIGHT), 0);  // the quiet zone, in the background colour
        lv_obj_set_style_border_width(q, QR_QUIET, 0);
        lv_qrcode_update(q, qr.data(), qr.size());
    }
#endif
    // Same size as the title: the line under a QR is the instruction, and 16 px grey was too small to read. All three
    // a size smaller where the round screen hasn't the room (notice_fit).
    lv_obj_t* b = make_label(s_notice, paint::text_font(), 0xFFFFFF);
    lv_obj_set_width(b, 330);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(b, 4, 0);
    lv_label_set_text(b, body.c_str());
    s_notice_body = b;
    s_notice_hint = nullptr;
    if (!qr.empty()) {
        s_notice_hint = make_label(s_notice, paint::text_font(), paint::G2);
        lv_label_set_text(s_notice_hint, hint.empty() ? "Tap to close" : hint.c_str());
    }
    notice_fit();
    refresh_reply_stop();
    ring_leds_tick();
}

void hide_notice() {
    if (s_notice) {
        lv_obj_delete(s_notice);
        s_notice = nullptr;
        s_notice_title = s_notice_body = s_notice_hint = s_notice_mark = nullptr;
        s_notice_reveal.clear();
        refresh_reply_stop();
        ring_leds_tick();
    }
}

bool notice_visible() { return s_notice != nullptr; }

void show_question(const std::string& title, const std::string& body) {
    if (s_notice) lv_obj_delete(s_notice);
    s_notice_text.clear();
    s_notice_reveal.clear();
    s_notice_title = s_notice_body = s_notice_hint = s_notice_mark = nullptr;
    s_notice_kind = ring::Notice::Question;
    s_notice = lv_obj_create(lv_layer_top());
    lockscreen::raise();  // the screen lock stays over it: it waits until the PIN
    lv_obj_remove_style_all(s_notice);
    lv_obj_set_size(s_notice, W, H);
    lv_obj_set_style_bg_color(s_notice, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_notice, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_CLICKABLE);  // takes every touch: answers_touch
    lv_obj_set_flex_flow(s_notice, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_notice, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_notice_pad = 14;
    lv_obj_set_style_pad_row(s_notice, s_notice_pad, 0);

    lv_obj_t* t = make_label(s_notice, paint::text_font(), paint::G1);
    lv_obj_set_width(t, 330);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(t, title.c_str());
    s_notice_title = t;
    lv_obj_t* b = make_label(s_notice, &font_rsvp_38, 0xFFFFFF);
    lv_obj_set_width(b, 380);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(b, body.c_str());

    lv_obj_t* row = lv_obj_create(s_notice);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, (int)(2 * paint::ANSWER_W + paint::ANSWER_GAP), (int)paint::ANSWER_H);
    lv_obj_set_style_margin_top(row, 10, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, answers_draw, LV_EVENT_DRAW_MAIN, nullptr);
    s_answer_down = s_answer_lit = -1;
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST,
                              LV_EVENT_SHORT_CLICKED})
        lv_obj_add_event_cb(s_notice, answers_touch, c, row);
    notice_fit();
    refresh_reply_stop();
    ring_leds_tick();
}

void show_steps(const Steps& s) {
    if (s_notice && s_steps_timer && s.progress >= 0) {  // the steps that are up, further on: that segment alone
        Steps same = s;
        same.progress = s_steps.progress;
        if (same == s_steps) {
            s_steps.progress = s.progress;
            // One step: its segment is the whole ring, and the count's line says the percentage.
            if (s.total > 1) steps_invalidate_current();
            else lv_obj_invalidate(s_notice);
            ring_leds_tick();
            return;
        }
    }
    if (s_notice) lv_obj_delete(s_notice);
    s_notice_text.clear();
    s_notice_reveal.clear();
    s_notice_title = s_notice_body = s_notice_hint = s_notice_mark = nullptr;
    s_notice_kind = ring::Notice::Setup;
    s_steps = s;
    s_steps_opa = steps_breath();
    s_notice = lv_obj_create(lv_layer_top());
    lockscreen::raise();  // the screen lock stays over it
    lv_obj_remove_style_all(s_notice);
    lv_obj_set_size(s_notice, W, H);
    lv_obj_set_style_bg_color(s_notice, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_notice, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_notice, notice_event_cb, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_notice, steps_draw, LV_EVENT_DRAW_MAIN_END, nullptr);
    lv_obj_add_event_cb(s_notice, steps_deleted, LV_EVENT_DELETE, nullptr);
    s_steps_timer = lv_timer_create(steps_breathe, 50, nullptr);
    refresh_reply_stop();
    ring_leds_tick();
}

void set_ring_dot(ring::Dot d) {
    if (d == s_ring_dot) return;
    s_ring_dot = d;
    ring_leds_tick();
}

void ring_blink(ring::Blink b) {
    s_ring_blink = b;
    s_ring_blink_at = ring_now();
    ring_leds_tick();
}

void set_ring_connecting(bool on) {
    if (on == s_ring_connecting) return;
    s_ring_connecting = on;
    ring_leds_tick();
}

void ring_force(const ring::State* s) {
    s_ring_forced = s != nullptr;
    s_ring_raw = false;
    if (s) s_ring_force = *s;
    ring_leds_tick();
}

void ring_force_leds(const uint32_t* leds) {
    s_ring_raw = leds != nullptr;
    s_ring_forced = false;
    if (leds) std::copy(leds, leds + board::LED_COUNT, s_ring_raw_leds);
    ring_leds_tick();
}

void set_text_size(int size) {
    paint::set_text_size(size);
    if (!s_tv) return;  // before init()
    const lv_font_t* f = paint::text_font();
    const int lh = paint::text_line_h(f);
    if (s_you) lv_obj_set_style_text_font(s_you, f, 0);
    if (s_you_text) {
        lv_obj_set_style_text_font(s_you_text, f, 0);
        lv_obj_set_height(s_you_text, 2 * lh + 8);
        lv_obj_align(s_you_text, LV_ALIGN_TOP_MID, 0, 58 + lh + 4);
    }
    if (s_status) apply_visibility();
    notice_fit();
    status::refresh();
    shade::refresh();
    wizard::refresh();
    tutorial::refresh();
    lockscreen::refresh();
    refresh_reply_stop();
    if (s_page_hint) lv_obj_invalidate(s_page_hint);
    if (s_boot_hold) lv_obj_invalidate(s_boot_hold);
    if (s_standby) lv_obj_invalidate(s_standby);
    if (s_notice) lv_obj_invalidate(s_notice);
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
}

}  // namespace ui

namespace ui {
void set_page_style(PageStyle st) {
    if (st == s_default_style) return;
    s_default_style = st;
    if (!s_tv) return;  // before init()
    build();
}
PageStyle page_style() { return cur_style(); }
void set_level_override(float mic, float out) {
    s_override_mic = mic;
    s_override_out = out;
}
void hold_still() {
    s_still = true;
    s_a.blink = 0, s_a.blink_start = 0;
    s_a.look_x = s_a.look_y = s_a.look_tx = s_a.look_ty = 0;
    s_a.lay = s_layout == Layout::Convo ? 1.0f : 0.0f;
    s_brief_cy = s_want_status ? BRIEF_CY : H / 2.0f;
}
}  // namespace ui
