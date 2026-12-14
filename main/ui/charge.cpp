// The cable's moment (ui.h charge, charge.h): lightning when the cable goes in, a dip when it comes out, light filling
// the face when the battery is full.
//
// Plug: four strikes in 0.6 s from the screen's edge onto the face (at 0.10, 0.26 (two at once), 0.43 and 0.58 s), each
// 0.14 s long. Each lights the face (and the screen a little, in its colour) and shakes it (7 px across, 4 down, 4%
// bigger), dying away over 0.07 s. The bolts are lines: a glow, a halo and a white core, a new shape every 33 ms. Over by 0.95 s.
// Unplug: the face sinks 8 px and shrinks 2.5% and comes back over 0.6 s; a small spark fizzles at the bottom edge.
// Full: light rises through the face from its bottom to its top (0.05 .. 0.85 s), then it glows (to 0.95 s), lifts a
// little and settles; the glow is gone at 1.7 s.
// Bump: one strike's flash and light without its bolt, and a smaller shake: gone by 0.4 s.

#include "charge.h"

#include <algorithm>
#include <cmath>

#include "paint.h"
#include "ui.h"
#include "ui_parts.h"

namespace {

using namespace paint;

constexpr float PLUG_S = 0.95f, UNPLUG_S = 0.7f, FULL_S = 1.75f, BUMP_S = 0.4f;
constexpr float TAIL_S = 0.15f;  // moving() stays true this long after, for the face's last frame at rest
struct Strike {
    float at;
    int n;
    float deg[2];  // where on the edge each bolt starts (0 = 3 o'clock, clockwise)
};
constexpr Strike STRIKES[] = {{0.10f, 1, {200, 0}}, {0.26f, 2, {-22, 202}}, {0.43f, 1, {158, 0}}, {0.58f, 1, {24, 0}}};
constexpr float STRIKE_S = 0.14f, DECAY_S = 0.07f;

lv_obj_t* s_obj = nullptr;
bool s_on = false;
ui::Charge s_kind = ui::Charge::Plug;
uint32_t s_at = 0;
float s_t = 0;  // the moment's time in its last tick: every strip of the screen drawn till the next is of that time
float secs() { return lv_tick_elaps(s_at) / 1000.0f; }
float length() {
    switch (s_kind) {
        case ui::Charge::Plug: return PLUG_S;
        case ui::Charge::Unplug: return UNPLUG_S;
        case ui::Charge::Bump: return BUMP_S;
        default: return FULL_S;
    }
}
float rad(float deg) { return deg * PI / 180; }

// A small random of its own (mulberry32), so a bolt's shape is the same in every strip of one frame.
struct Rng {
    uint32_t a;
    float next() {
        a += 0x6D2B79F5u;
        uint32_t t = a;
        t = (t ^ (t >> 15)) * (t | 1);
        t ^= t + (t ^ (t >> 7)) * (t | 61);
        return (float)((t ^ (t >> 14)) >> 8) / 16777216.0f;
    }
};

// A jagged line from (x0, y0) to (x1, y1): each segment's middle pushed sideways, `levels` times, by less each time.
// 2^levels + 1 points into xs, ys.
int jag(float x0, float y0, float x1, float y1, Rng& r, float disp, int levels, float* xs, float* ys) {
    int n = 2;
    xs[0] = x0, ys[0] = y0, xs[1] = x1, ys[1] = y1;
    for (int l = 0; l < levels; l++) {
        for (int i = n - 1; i > 0; i--) {  // spread the points out, then fill the gaps
            xs[2 * i] = xs[i], ys[2 * i] = ys[i];
        }
        for (int i = 1; i < 2 * n - 1; i += 2) {
            const float ax = xs[i - 1], ay = ys[i - 1], bx = xs[i + 1], by = ys[i + 1];
            const float dx = bx - ax, dy = by - ay, len = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
            const float o = (r.next() - 0.5f) * disp;
            xs[i] = (ax + bx) / 2 - dy / len * o, ys[i] = (ay + by) / 2 + dx / len * o;
        }
        n = 2 * n - 1;
        disp *= 0.56f;
    }
    return n;
}

uint32_t lighten(uint32_t c, float k) {
    auto ch = [&](int s) { const int v = (c >> s) & 0xFF; return (uint32_t)(v + (255 - v) * k) << s; };
    return ch(16) | ch(8) | ch(0);
}

// The pieces of a line in this strip of the screen (LVGL draws it 20 lines at a time): the others are left out.
void polyline(Painter& p, const float* xs, const float* ys, int n, float w, uint32_t c, int opa) {
    const lv_area_t& a = p.L->_clip_area;
    for (int i = 0; i + 1 < n; i++) {
        const float lo = std::min(ys[i], ys[i + 1]) - w, hi = std::max(ys[i], ys[i + 1]) + w;
        if (hi < a.y1 || lo > a.y2) continue;
        p.line(xs[i], ys[i], xs[i + 1], ys[i + 1], w, c, opa);
    }
}

// One bolt with two branches, in colour c, alpha 0..1, its widths times k.
void bolt(Painter& p, float x0, float y0, float x1, float y1, uint32_t seed, float alpha, float k, uint32_t c) {
    constexpr int MAIN = 5, BRANCH = 3;  // 33 points, and 9 for each branch
    float mx[33], my[33], bx[2][9], by[2][9];
    Rng r{seed};
    const float len = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
    const int n = jag(x0, y0, x1, y1, r, len * 0.32f, MAIN, mx, my);
    int bn = 0;
    for (int b = 0; b < 2; b++) {
        const int i = (int)(n * (0.3f + r.next() * 0.4f));
        const float a = std::atan2(y1 - y0, x1 - x0) + (r.next() < 0.5f ? -1 : 1) * rad(25 + r.next() * 25);
        const float bl = len * (0.18f + r.next() * 0.2f);
        bn = jag(mx[i], my[i], mx[i] + std::cos(a) * bl, my[i] + std::sin(a) * bl, r, bl * 0.4f, BRANCH, bx[b], by[b]);
    }
    const struct {
        float w;
        float opa;
        uint32_t c;
    } passes[] = {{12, 0.18f, c}, {5.5f, 0.55f, lighten(c, 0.3f)}, {2, 1.0f, lighten(c, 0.9f)}};
    for (const auto& ps : passes) {
        const int opa = (int)(255 * ps.opa * alpha);
        if (opa < 3) continue;
        polyline(p, mx, my, n, ps.w * k, ps.c, opa);
        for (int b = 0; b < 2; b++) polyline(p, bx[b], by[b], bn, ps.w * k * 0.55f, ps.c, opa);
    }
}

// How much the screen flashes now (0..1): each strike's, dying away; a bump's, at once.
float flash(float t) {
    if (s_kind == ui::Charge::Bump) return std::exp(-t / DECAY_S);
    float f = 0;
    for (const Strike& s : STRIKES)
        if (t >= s.at) f = std::max(f, std::exp(-(t - s.at) / DECAY_S));
    return f;
}

void draw_cb(lv_event_t* e) {
    if (!s_on) return;
    Painter p{lv_event_get_layer(e)};
    const float t = s_t;
    const ui::Spot a = ui::avatar_spot();
    const uint32_t frame = (uint32_t)(t * 30);
    if (s_kind == ui::Charge::Plug || s_kind == ui::Charge::Bump) {
        if (const float f = flash(t); f > 0.02f) {
            p.fill(a.color, (int)(30 * f));  // the dark lit a moment in the face's colour (the face lights itself: fx)
            p.ring(CX, CY, 226, 14, a.color, (int)(80 * f));
        }
        if (s_kind == ui::Charge::Bump) return;
        for (int k = 0; k < (int)(sizeof STRIKES / sizeof STRIKES[0]); k++) {
            const Strike& s = STRIKES[k];
            const float l = (t - s.at) / STRIKE_S;
            if (l < 0 || l > 1) continue;
            const float alpha = l < 0.25f ? 1 : 1 - (l - 0.25f) / 0.75f;
            for (int j = 0; j < s.n; j++) {
                Rng r{(uint32_t)(k * 97 + j * 13 + 7)};
                const float ta = s.deg[j] + (r.next() - 0.5f) * 30;
                bolt(p, CX + std::cos(rad(s.deg[j])) * 240, CY + std::sin(rad(s.deg[j])) * 240,
                     a.x + std::cos(rad(ta)) * a.r * 0.6f, a.y + std::sin(rad(ta)) * a.r * 0.6f,
                     (uint32_t)(k * 1000 + j * 100) + frame, alpha, 1, a.color);
            }
        }
    } else if (s_kind == ui::Charge::Unplug && t < 0.35f) {
        for (int j = 0; j < 2; j++) {
            Rng r{frame * 5 + j};
            const float x0 = CX + (r.next() - 0.5f) * 30, x1 = CX + (r.next() - 0.5f) * 60, y1 = 430 - r.next() * 20;
            bolt(p, x0, 452, x1, y1, frame * 9 + j, 1 - t / 0.35f, 0.55f, a.color);
        }
    }
}

// Whether the object has anything to draw at t.
bool drawing(float t) {
    return (s_kind == ui::Charge::Plug && t < PLUG_S) || (s_kind == ui::Charge::Unplug && t < 0.35f) ||
           (s_kind == ui::Charge::Bump && t < 0.3f);
}

void show(bool on) {
    if (!s_obj) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
}

}  // namespace

namespace charge {

void init(lv_obj_t* screen) {
    s_obj = lv_obj_create(screen);
    lv_obj_remove_style_all(s_obj);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);  // taps and swipes reach the home screen under it
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_obj, W, H);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
}

void tick() {
    if (!s_on) return;
    const float t = secs();
    if (t > length() + TAIL_S || !ui::home_clear()) {  // over, or something came over the home screen
        s_on = false;
        show(false);
        return;
    }
    s_t = t;
    const bool d = drawing(t);
    show(d);
    if (d) lv_obj_invalidate(s_obj);
}

Fx fx() {
    Fx f;
    if (!s_on) return f;
    const float t = secs();
    if (s_kind == ui::Charge::Plug) {
        for (int k = 0; k < (int)(sizeof STRIKES / sizeof STRIKES[0]); k++) {
            const Strike& s = STRIKES[k];
            if (t < s.at) continue;
            const float e = std::exp(-(t - s.at) / DECAY_S);
            f.dx += std::sin(t * 95 + k) * 7 * e;
            f.dy += std::cos(t * 81 + k) * 4 * e;
            f.grow += 0.04f * e;
        }
        f.lit = 0.6f * flash(t);  // each strike lights the face from inside
    } else if (s_kind == ui::Charge::Bump) {
        const float e = std::exp(-t / DECAY_S);
        f.dx = std::sin(t * 95) * 4 * e, f.dy = std::cos(t * 81) * 3 * e;
        f.lit = 0.6f * e;
    } else if (s_kind == ui::Charge::Unplug) {
        const float d = std::sin(PI * seg(t, 0.05f, 0.6f));
        f.dy = 8 * d;
        f.grow = -0.025f * d;
    } else {
        if (t < 0.85f) {
            f.fill = ease(seg(t, 0.05f, 0.85f));
            f.lit = 0.45f * seg(t, 0.05f, 0.2f);
        } else {
            const float g = t < 0.95f ? seg(t, 0.85f, 0.95f) : 1 - ease(seg(t, 0.95f, 1.7f));
            f.lit = std::max(0.45f * (1 - ease(seg(t, 0.85f, 1.6f))), 0.95f * g);
        }
        const float b = std::sin(PI * seg(t, 0.82f, 1.3f));
        f.grow = 0.05f * b;
        f.dy = -6 * b;
    }
    return f;
}

bool moving() { return s_on; }

}  // namespace charge

namespace ui {

void charge(Charge c) {
    if (!home_clear()) return;  // over the panels, the settings, a lesson, the lock or a conversation: nothing shows
    status::glance_off();
    s_kind = c;
    s_at = lv_tick_get();
    s_t = 0;
    s_on = true;
    show(drawing(0));
    if (s_obj) lv_obj_invalidate(s_obj);
}

bool charge_playing() { return s_on; }

void charge_light(lv_layer_t* layer, float cx, float cy, float r, float lit, float fill) {
    avatar_at(cx, cy, r);
    if (lit < 0.01f || r < 1) return;
    Painter p{layer};
    const lv_area_t old = p.clip(0, cy + r - fill * 2 * r, W, H);
    p.disc(cx, cy, r, WHITE, (int)(127 * std::min(1.0f, lit)));
    p.unclip(old);
}

}  // namespace ui
