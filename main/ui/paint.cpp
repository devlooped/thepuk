// Immediate-mode drawing with LVGL's primitives (paint.h).
#include "paint.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>
#include "src/misc/lv_area_private.h"  // lv_area_intersect
#include "src/misc/lv_text_private.h"  // lv_text_encoded_next

namespace paint {

namespace {
int iround(float v) { return (int)std::lround(v); }
lv_color_t hex(uint32_t c) { return lv_color_hex(c); }
lv_opa_t opa8(int o) { return (lv_opa_t)std::clamp(o, 0, 255); }
// Nothing of the box x0..x1, y0..y1 is in the part of the screen being drawn. The screen is drawn a strip of 20
// lines at a time, and a draw callback runs for every strip: a shape LVGL is handed costs an allocation and a
// place in its list even when the strip doesn't show it (on the puck about 30 us each, 10,000 of them for one
// frame of the Jarvis HUD). So what is outside the strip isn't handed over. 2 px of margin for soft edges.
bool off(const lv_layer_t* L, float x0, float y0, float x1, float y1) {
    const lv_area_t& c = L->_clip_area;
    return x1 < c.x1 - 2 || x0 > c.x2 + 2 || y1 < c.y1 - 2 || y0 > c.y2 + 2;
}
int s_text_size = 1;  // 0 Smaller (24), 1 Normal (30, default), 2 Larger (32)
}  // namespace

const lv_font_t* text_font(int size) {
    static const lv_font_t* const FONTS[3] = {&font_ui_24, &font_ui_30, &font_ui_32};
    return FONTS[std::clamp(size, 0, 2)];
}
const lv_font_t* text_font() { return text_font(s_text_size); }

int round_lines(const char* text, const lv_font_t* f, float max_w, float cx, float y, float inset, int line_space,
                int* lines) {
    if (!f) f = text_font();
    const int lh = lv_font_get_line_height(f);
    // A line's ink, from its top: a capital's top down to a descender's foot (LVGL places a glyph so: lv_draw_label.c).
    const int base = lh - f->base_line;
    lv_font_glyph_dsc_t g;
    const int top = lv_font_get_glyph_dsc(f, &g, 'H', 0) ? base - g.box_h - g.ofs_y : 0;
    const int foot = lv_font_get_glyph_dsc(f, &g, 'p', 0) ? base - g.ofs_y : lh;
    lv_text_attributes_t a = {};
    a.line_space = line_space;
    a.max_width = (int32_t)max_w;
    a.text_flags = LV_TEXT_FLAG_NONE;
    int n = 0, fit = 0;
    bool cut = false;
    for (uint32_t at = 0; text && text[at];) {
        int32_t w = 0;
        const uint32_t len = lv_text_get_next_line(&text[at], LV_TEXT_LEN_MAX, f, &w, &a);
        if (!len) break;
        // Its farthest corners from the middle: the end of a line further from it, up or down.
        const float d = std::max(std::fabs(y + top - CY), std::fabs(y + foot - CY));
        const float half = std::max(std::fabs(cx - w / 2.0f - CX), std::fabs(cx + w / 2.0f - CX));
        if (!cut && half <= chord(CY + d, inset)) fit++;
        else cut = true;
        n++;
        y += lh + line_space;
        at += len;
    }
    if (lines) *lines = n;
    return fit;
}

bool fits_round(const char* text, const lv_font_t* f, float max_w, float cx, float y, float inset, int line_space) {
    int n = 0;
    return round_lines(text, f, max_w, cx, y, inset, line_space, &n) == n;
}
int text_size() { return s_text_size; }
void set_text_size(int size) { s_text_size = std::clamp(size, 0, 2); }
int wrapped_h(const char* text, int max_w, const lv_font_t* f) {
    if (!text || !*text) return 0;
    if (!f) f = text_font();
    lv_point_t sz{};
    lv_text_get_size(&sz, text, f, 0, 0, max_w, LV_TEXT_FLAG_NONE);
    return (int)sz.y;
}

float ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}
float seg(float t, float a, float b) { return std::clamp((t - a) / (b - a), 0.0f, 1.0f); }
float chord(float y, float inset) {
    const float r = W / 2.0f - inset, d = y - CY;
    return std::fabs(d) >= r ? 0 : std::sqrt(r * r - d * d);
}

// ---------------------------------------------------------------- painter ---

lv_area_t Painter::clip(float x0, float y0, float x1, float y1) {
    const lv_area_t old = L->_clip_area;
    const lv_area_t want = {iround(x0), iround(y0), iround(x1) - 1, iround(y1) - 1};
    lv_area_t both;
    if (lv_area_intersect(&both, &old, &want)) L->_clip_area = both;
    else mute = true;  // nothing of it is in the part being drawn
    return old;
}

void Painter::unclip(const lv_area_t& old) {
    L->_clip_area = old;
    mute = false;
}

void Painter::rect(float x, float y, float w, float h, float radius, uint32_t c, int opa) {
    if (mute) return;
    x += ox, y += oy, opa = (int)(opa * alpha);
    if (off(L, x, y, x + w, y + h)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = hex(c);
    d.bg_opa = opa8(opa);
    d.radius = iround(radius);
    lv_area_t a = {iround(x), iround(y), iround(x + w) - 1, iround(y + h) - 1};
    lv_draw_rect(L, &d, &a);
}

void Painter::frame(float x, float y, float w, float h, float radius, float border, uint32_t c, int opa) {
    if (mute) return;
    x += ox, y += oy, opa = (int)(opa * alpha);
    if (off(L, x, y, x + w, y + h)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = hex(c);
    d.border_opa = opa8(opa);
    d.border_width = iround(border);
    d.radius = iround(radius);
    lv_area_t a = {iround(x), iround(y), iround(x + w) - 1, iround(y + h) - 1};
    lv_draw_rect(L, &d, &a);
}

void Painter::fill(uint32_t c, int opa) { rect(-ox, -oy, W, H, 0, c, opa); }

void Painter::disc(float cx, float cy, float r, uint32_t c, int opa) {
    rect(cx - r, cy - r, 2 * r, 2 * r, LV_RADIUS_CIRCLE, c, opa);
}

void Painter::arc(float cx, float cy, float r, float w, float a0, float a1, uint32_t c, int opa, bool round) {
    cx += ox, cy += oy, opa = (int)(opa * alpha);
    if (a1 <= a0 || opa <= 0 || mute) return;
    if (const float R = r + w / 2 + 1; off(L, cx - R, cy - R, cx + R, cy + R)) return;  // the whole circle's box
    // LVGL brings an angle of 360 or more back into the circle, but takes one below 0 as 0: an arc from -42 to 42 (the
    // speaker's waves) came out as its lower half. So a start below 0 goes round once, with its end.
    while (a0 < 0) a0 += 360, a1 += 360;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = hex(c);
    d.opa = opa8(opa);
    d.width = std::max(1, iround(w));
    d.center = {iround(cx), iround(cy)};
    d.radius = (uint16_t)std::max(1, iround(r + w / 2));
    d.start_angle = iround(a0);
    d.end_angle = iround(a1);
    d.rounded = round && a1 - a0 < 359;
    if (a1 - a0 >= 359) {
        lv_draw_arc(L, &d);
        return;
    }
    // A part of a circle is drawn inside its own box only: LVGL works an arc out across the whole circle's width, row
    // by row, whatever part of it the arc is.
    lv_area_t box, both;
    lv_draw_arc_get_area(d.center.x, d.center.y, d.radius, d.start_angle % 360, d.end_angle % 360, d.width, d.rounded, &box);
    lv_area_increase(&box, 2, 2);
    const lv_area_t strip = L->_clip_area;
    if (!lv_area_intersect(&both, &strip, &box)) return;
    L->_clip_area = both;
    lv_draw_arc(L, &d);
    L->_clip_area = strip;
}

void Painter::ring(float cx, float cy, float r, float w, uint32_t c, int opa) { arc(cx, cy, r, w, 0, 360, c, opa, false); }

void Painter::line(float x0, float y0, float x1, float y1, float w, uint32_t c, int opa, bool round) {
    if (mute) return;
    x0 += ox, x1 += ox, y0 += oy, y1 += oy, opa = (int)(opa * alpha);
    if (const float m = w / 2 + 1; off(L, std::min(x0, x1) - m, std::min(y0, y1) - m, std::max(x0, x1) + m, std::max(y0, y1) + m))
        return;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = hex(c);
    d.opa = opa8(opa);
    d.width = std::max(1, iround(w));
    d.p1 = {iround(x0), iround(y0)};
    d.p2 = {iround(x1), iround(y1)};
    d.round_start = d.round_end = round;
    lv_draw_line(L, &d);
}

void Painter::tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c, int opa) {
    if (mute) return;
    x0 += ox, x1 += ox, x2 += ox, y0 += oy, y1 += oy, y2 += oy, opa = (int)(opa * alpha);
    if (off(L, std::min({x0, x1, x2}), std::min({y0, y1, y2}), std::max({x0, x1, x2}), std::max({y0, y1, y2}))) return;
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.color = hex(c);
    d.opa = opa8(opa);
    d.p[0] = {iround(x0), iround(y0)};
    d.p[1] = {iround(x1), iround(y1)};
    d.p[2] = {iround(x2), iround(y2)};
    lv_draw_triangle(L, &d);
}

int text_w_of(const char* s, const lv_font_t* f, int space) {
    if (!f) f = text_font();
    lv_point_t sz;
    lv_text_get_size(&sz, s, f, space, 4, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

int Painter::text_w(const char* s, const lv_font_t* f, int space) { return text_w_of(s, f, space); }

void Painter::text(float cx, float cy, const char* s, uint32_t c, const lv_font_t* f, int opa, int align, int space) {
    if (mute) return;
    if (!f) f = text_font();
    cx += ox, cy += oy, opa = (int)(opa * alpha);
    {   // before measuring it: a strip its lines can't reach
        int lines = 1;
        for (const char* q = s; *q; q++) lines += *q == '\n';
        const float half = lines * (lv_font_get_line_height(f) + 4) / 2.0f + 2;
        if (off(L, -1e6f, cy - half, 1e6f, cy + half)) return;
    }
    lv_point_t sz;
    lv_text_get_size(&sz, s, f, space, 4, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = s;
    d.text_local = 1;  // copied: the string needn't outlive the call
    d.font = f;
    d.color = hex(c);
    d.opa = opa8(opa);
    d.line_space = 4;
    d.letter_space = space;
    d.align = align < 0 ? LV_TEXT_ALIGN_LEFT : align > 0 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER;
    const int x = align < 0 ? iround(cx) : align > 0 ? iround(cx) - sz.x : iround(cx - sz.x / 2.0f);
    lv_area_t a = {x, iround(cy - sz.y / 2.0f), x + sz.x, iround(cy - sz.y / 2.0f) + sz.y};
    lv_draw_label(L, &d, &a);
}

void Painter::arc_text(float r, float angle, const char* s, uint32_t c, const lv_font_t* f, int opa, bool inside) {
    if (mute) return;
    if (!f) f = text_font();
    // As LVGL's arc label: one rotated letter at a time, each centred on its place along the circle. A title's
    // letters, on the stack: it is drawn in every frame of a slide.
    constexpr int MAX = 48;
    uint32_t cps[MAX];
    float ws[MAX];
    int n = 0;
    for (uint32_t i = 0; s[i] && n < MAX;) cps[n++] = lv_text_encoded_next(s, &i);
    float total = 0;
    for (int i = 0; i < n; i++) {
        ws[i] = (float)lv_font_get_glyph_width(f, cps[i], i + 1 < n ? cps[i + 1] : 0);
        total += ws[i];
    }
    const float dir = inside ? 1.0f : -1.0f;  // at the bottom, left to right is anticlockwise
    float along = -total / 2;
    for (int i = 0; i < n; i++) {
        const float a = angle + dir * (along + ws[i] / 2) / r * 180 / PI;
        along += ws[i];
        if (cps[i] == ' ') continue;
        lv_draw_letter_dsc_t d;
        lv_draw_letter_dsc_init(&d);
        d.font = f;
        d.color = hex(c);
        d.opa = opa8((int)(opa * alpha));
        d.unicode = cps[i];
        d.rotation = iround((a + (inside ? 90 : -90)) * 10);
        lv_point_t pt = {iround(CX + ox + std::cos(a * PI / 180) * r), iround(CY + oy + std::sin(a * PI / 180) * r)};
        // A turned letter reaches at most its own height and width from its place: twice the line's height is ample.
        if (const float m = 2.0f * lv_font_get_line_height(f); off(L, pt.x - m, pt.y - m, pt.x + m, pt.y + m)) continue;
        lv_draw_letter(L, &d, &pt);
    }
}

// ------------------------------------------------------------------ icons ---

namespace {
// One wire stroke across the icon set (~3.8 px at 36 px, floor 2 px at small sizes).
float stroke(float size) { return std::max(2.0f, size * 0.105f); }
}  // namespace

void Painter::wifi(float cx, float cy, float size, Wifi st, uint32_t c, int opa, float t) {
    // A dot and three arcs over it, as a phone's, at any size; weak: lit in amber, lost: struck through in red.
    const float w = stroke(size);
    const float by = cy + size * 0.42f;  // the dot
    int lit = st == Wifi::Good ? 3 : st == Wifi::Fair ? 2 : st == Wifi::Weak ? 1 : 0;
    if (st == Wifi::Connecting) lit = (int)(t * 4) % 4;  // 0: the dot alone, then one more arc each step
    const uint32_t on = st == Wifi::Weak ? AMBER : c;
    for (int i = 0; i < 3; i++) {
        const bool l = i < lit;
        arc(cx, by, size * (0.30f + 0.27f * i), w, 225, 315, l ? on : c, l ? opa : opa * (st == Wifi::Lost ? 90 : 60) / 255);
    }
    disc(cx, by, w * 0.8f, st == Wifi::Weak ? AMBER : c, st == Wifi::Lost || st == Wifi::Off ? opa * 110 / 255 : opa);
    if (st == Wifi::Lost) line(cx - size * 0.42f, cy - size * 0.36f, cx + size * 0.42f, cy + size * 0.40f, w, RED, opa);
}

void Painter::bolt(float cx, float cy, float h, uint32_t c, int opa) {
    const float w = h * 0.55f;
    tri(cx + w * 0.25f, cy - h / 2, cx - w / 2, cy + h * 0.08f, cx + w * 0.05f, cy + h * 0.08f, c, opa);
    tri(cx - w * 0.25f, cy + h / 2, cx + w / 2, cy - h * 0.08f, cx - w * 0.05f, cy - h * 0.08f, c, opa);
}

void Painter::battery(float cx, float cy, float w, int pct, bool charging, uint32_t c, int opa) {
    const float h = w * 0.50f, b = std::max(2.0f, w * 0.06f), nub = std::max(2.0f, w * 0.07f);
    const float x = cx - (w + nub) / 2, y = cy - h / 2;
    frame(x, y, w, h, h * 0.24f, b, c, opa);
    rect(x + w + 1, cy - h * 0.2f, nub, h * 0.4f, nub / 2, c, opa);
    if (pct < 0) return;  // no battery: the outline alone
    const float pad = b + std::max(1.0f, w * 0.045f), iw = w - 2 * pad, ih = h - 2 * pad;
    const uint32_t fc = charging ? GREEN : pct <= 15 ? RED : c;
    rect(x + pad, y + pad, std::max(ih * 0.5f, iw * std::clamp(pct, 0, 100) / 100.0f), ih, ih * 0.22f, fc, opa);
}

void Painter::gear(float cx, float cy, float r, uint32_t c, int opa, uint32_t) {
    // A cog's outline, six broad teeth (one at the top), and its hub hole as a ring: drawn as lines only, so nothing
    // stays opaque while it fades. Thin rays round a disc read as the sun beside it; these don't.
    // r1, r2: the body's and the tips' radius, at the middle of the stroke.
    const float w = stroke(2 * r), r2 = r * 0.97f - w / 2, r1 = r * 0.71f - w / 2, hub = r * 0.27f;
    const float base = 18, top = 13;  // each tooth's half-width, in degrees, where it leaves the body and at its tip
    auto at = [&](float rad, float deg, float& x, float& y) {
        x = cx + std::cos(deg * PI / 180) * rad, y = cy + std::sin(deg * PI / 180) * rad;
    };
    for (int i = 0; i < 6; i++) {
        const float a = 270 + i * 60;
        float x0, y0, x1, y1;
        at(r1, a - base, x0, y0), at(r2, a - top, x1, y1);
        line(x0, y0, x1, y1, w, c, opa);
        arc(cx, cy, r2, w, a - top, a + top, c, opa);
        at(r2, a + top, x0, y0), at(r1, a + base, x1, y1);
        line(x0, y0, x1, y1, w, c, opa);
        arc(cx, cy, r1, w, a + base, a + 60 - base, c, opa);  // the body, to the next tooth
    }
    ring(cx, cy, hub, w, c, opa);
}

void Painter::wrench(float cx, float cy, float size, uint32_t c, int opa) {
    // Diagonal handle + open jaw facing top-right on a 24-unit grid: "not set up yet", distinct from Settings' gear.
    const float k = size / 24.0f, x0 = cx - 12.0f * k, y0 = cy - 12.0f * k, w = stroke(size);
    line(x0 + 4.5f * k, y0 + 19.5f * k, x0 + 12.8f * k, y0 + 11.2f * k, w * 1.1f, c, opa);
    arc(x0 + 16.2f * k, y0 + 7.8f * k, 4.6f * k, w, 10, 260, c, opa, true);
}

void Painter::cart_add(float cx, float cy, float size, uint32_t c, int opa) {
    // Shopping cart silhouette with a crisp '+' at top-right on a 24-unit grid.
    const float k = size / 24.0f, x0 = cx - 12.0f * k, y0 = cy - 12.0f * k, w = stroke(size);
    auto L = [&](float ax, float ay, float bx, float by) {
        line(x0 + ax * k, y0 + ay * k, x0 + bx * k, y0 + by * k, w, c, opa);
    };
    L(1.5f, 4.0f, 5.0f, 4.0f);     // handle
    L(5.0f, 4.0f, 7.5f, 16.0f);    // left wall
    L(7.5f, 16.0f, 19.0f, 16.0f);  // bottom rail
    L(19.0f, 16.0f, 21.0f, 10.5f); // right wall
    L(6.0f, 8.5f, 13.5f, 8.5f);    // top rail (stops short of '+')
    const float wr = std::max(1.5f, w * 0.72f);
    disc(x0 + 9.0f * k, y0 + 20.0f * k, wr, c, opa);
    disc(x0 + 17.5f * k, y0 + 20.0f * k, wr, c, opa);
    L(15.0f, 5.5f, 21.0f, 5.5f);   // '+' horizontal
    L(18.0f, 2.5f, 18.0f, 8.5f);   // '+' vertical
}

void Painter::chevron(float cx, float cy, float size, Dir d, float w, uint32_t c, int opa) {
    const float a = size / 2, b = size / 4;  // half the opening, half the depth
    switch (d) {
        case Dir::Up:
            line(cx - a, cy + b, cx, cy - b, w, c, opa);
            line(cx, cy - b, cx + a, cy + b, w, c, opa);
            break;
        case Dir::Down:
            line(cx - a, cy - b, cx, cy + b, w, c, opa);
            line(cx, cy + b, cx + a, cy - b, w, c, opa);
            break;
        case Dir::Left:
            line(cx + b, cy - a, cx - b, cy, w, c, opa);
            line(cx - b, cy, cx + b, cy + a, w, c, opa);
            break;
        case Dir::Right:
            line(cx - b, cy - a, cx + b, cy, w, c, opa);
            line(cx + b, cy, cx - b, cy + a, w, c, opa);
            break;
    }
}

void Painter::speaker(float cx, float cy, float size, uint32_t c, int opa, int waves) {
    const float s = size, x = cx - s * 0.30f;
    rect(x - s * 0.20f, cy - s * 0.16f, s * 0.24f, s * 0.32f, s * 0.04f, c, opa);
    // The cone in one triangle, its tip hidden in the body: two triangles left a seam where they met.
    tri(x - s * 0.18f, cy, x + s * 0.22f, cy - s * 0.40f, x + s * 0.22f, cy + s * 0.40f, c, opa);
    const float w = stroke(s);
    for (int i = 0; i < waves; i++) arc(x + s * 0.16f, cy, s * (0.24f + 0.20f * i), w, -42, 42, c, opa);
    if (waves == 0) {  // muted: a cross
        line(cx + s * 0.14f, cy - s * 0.16f, cx + s * 0.44f, cy + s * 0.16f, w, c, opa);
        line(cx + s * 0.44f, cy - s * 0.16f, cx + s * 0.14f, cy + s * 0.16f, w, c, opa);
    }
}

void Painter::sun(float cx, float cy, float size, uint32_t c, int opa) {
    const float r = size / 2, w = stroke(size);
    disc(cx, cy, r * 0.40f, c, opa);
    for (int i = 0; i < 8; i++) {
        const float a = i * 45 * PI / 180;
        line(cx + std::cos(a) * r * 0.68f, cy + std::sin(a) * r * 0.68f, cx + std::cos(a) * r * 0.95f,
             cy + std::sin(a) * r * 0.95f, w, c, opa);
    }
}

void Painter::moon(float cx, float cy, float size, uint32_t c, int opa, uint32_t) {
    // Wire crescent from two intersecting arcs (outer R=0.44, inner r2=0.38 offset along -42 deg by d=0.42):
    // no opaque bite disc, so it fades cleanly with p.alpha on any background.
    const float w = stroke(size);
    const float R = size * 0.44f, d = size * 0.42f, r2 = size * 0.38f;
    const float phi = -42.0f * PI / 180.0f;
    const float ix = cx + d * std::cos(phi), iy = cy + d * std::sin(phi);
    arc(cx, cy, R, w, 10, 266, c, opa, true);
    arc(ix, iy, r2, w, 72, 204, c, opa, true);
}

void Painter::sleep_timer(float cx, float cy, float size, uint32_t c, int opa) {
    // Open clock dial + hands + small night star at top-right: "sleep after" (distinct from "sleep now"'s moon).
    const float w = stroke(size);
    const float r = size * 0.39f, mx = cx - size * 0.04f, my = cy + size * 0.04f;
    arc(mx, my, r, w, 5, 265, c, opa, true);
    line(mx, my, mx, my - r * 0.56f, w * 0.90f, c, opa);
    line(mx, my, mx + r * 0.44f, my + r * 0.22f, w * 0.90f, c, opa);
    sparkle(cx + size * 0.31f, cy - size * 0.31f, size * 0.32f, c, opa);
}

void Painter::qr(float cx, float cy, float size, uint32_t c, int opa) {
    // Three bold finder corners and one bottom-right dot: crisp and readable at 36 px.
    const float s = size, w = stroke(s), m = s * 0.43f, x = cx - s / 2, y = cy - s / 2;
    for (auto [mx, my] : {std::pair{x, y}, std::pair{x + s - m, y}, std::pair{x, y + s - m}})
        frame(mx, my, m, m, w * 0.65f, w, c, opa);
    disc(x + s - m / 2, y + s - m / 2, m * 0.28f, c, opa);
}

void Painter::mic(float cx, float cy, float size, uint32_t c, int opa, bool off) {
    const float s = size, w = stroke(s);
    if (off) line(cx - s * 0.42f, cy - s * 0.42f, cx + s * 0.42f, cy + s * 0.42f, w, c, opa);
    rect(cx - s * 0.16f, cy - s * 0.48f, s * 0.32f, s * 0.58f, s * 0.16f, c, opa);
    arc(cx, cy - s * 0.06f, s * 0.30f, w, 0, 180, c, opa);
    line(cx, cy + s * 0.26f, cx, cy + s * 0.46f, w, c, opa);
    line(cx - s * 0.18f, cy + s * 0.46f, cx + s * 0.18f, cy + s * 0.46f, w, c, opa);
}

void Painter::sparkle(float cx, float cy, float size, uint32_t c, int opa) {
    // A four-point star: two thin diamonds crossed.
    const float r = size / 2, k = r * 0.24f;
    tri(cx, cy - r, cx - k, cy, cx + k, cy, c, opa);
    tri(cx, cy + r, cx - k, cy, cx + k, cy, c, opa);
    tri(cx - r, cy, cx, cy - k, cx, cy + k, c, opa);
    tri(cx + r, cy, cx, cy - k, cx, cy + k, c, opa);
}

void Painter::check(float cx, float cy, float size, float w, uint32_t c, int opa) {
    const float s = size / 2;
    line(cx - s, cy, cx - s * 0.3f, cy + s * 0.65f, w, c, opa);
    line(cx - s * 0.3f, cy + s * 0.65f, cx + s, cy - s * 0.65f, w, c, opa);
}

void Painter::cross(float cx, float cy, float size, float w, uint32_t c, int opa) {
    const float s = size / 2;
    line(cx - s, cy - s, cx + s, cy + s, w, c, opa);
    line(cx - s, cy + s, cx + s, cy - s, w, c, opa);
}

// A phone's handset in outline, earpiece at the top left and mouthpiece at the bottom right, struck through from the
// bottom left: end the call. Drawn on a 24-unit grid (the common outline-icon one), size: its side; bg: what is behind
// it, the gap either side of the stroke through it.
void Painter::hangup(float cx, float cy, float size, uint32_t c, int opa, uint32_t bg) {
    const float k = size / 24, x0 = cx - 12 * k, y0 = cy - 12 * k, w = stroke(size);
    auto L = [&](float ax, float ay, float bx, float by) { line(x0 + ax * k, y0 + ay * k, x0 + bx * k, y0 + by * k, w, c, opa); };
    auto A = [&](float ax, float ay, float r, float a0, float a1) { arc(x0 + ax * k, y0 + ay * k, r * k, w, a0, a1, c, opa); };
    L(5, 4, 9, 4);  // the earpiece
    L(9, 4, 11, 9);
    L(11, 9, 8.5f, 10.5f);
    A(18.37f, 5.63f, 11, 116.3f, 153.7f);  // the inner curve
    L(13.5f, 15.5f, 15, 13);  // the mouthpiece
    L(15, 13, 20, 15);
    L(20, 15, 20, 19);
    A(18, 19, 2, 0, 90);
    A(18.97f, 5.03f, 16, 93.5f, 176.5f);  // the back
    A(5, 6, 2, 180, 270);
    line(x0 + 3 * k, y0 + 21 * k, x0 + 21 * k, y0 + 3 * k, w * 1.8f, bg, opa);  // the stroke through it, in a narrow gap
    line(x0 + 3 * k, y0 + 21 * k, x0 + 21 * k, y0 + 3 * k, w, c, opa);
}

void Painter::power(float cx, float cy, float size, uint32_t c, int opa) {
    const float r = size * 0.40f, w = stroke(size);
    arc(cx, cy + size * 0.04f, r, w, 300, 600, c, opa);
    line(cx, cy - size * 0.48f, cx, cy - size * 0.04f, w, c, opa);
}

void Painter::bot(float cx, float cy, float size, uint32_t c, int opa) {
    // A round bot's face as ui.cpp draws it at rest (a circle, shapes::eyes(Shape::Circle)), for where it is needed
    // at another size or place than the real one.
    disc(cx, cy, size / 2, c, opa);
    const uint32_t eye = (((c >> 16) & 0xFF) * 16 / 100) << 16 | (((c >> 8) & 0xFF) * 16 / 100) << 8 | ((c & 0xFF) * 16 / 100);
    for (int side = -1; side <= 1; side += 2) {
        const float ex = cx + side * 0.135f * size - 0.065f * size, ey = cy + 0.095f * size;
        rect(ex - 0.10f * size, ey - 0.075f * size, 0.20f * size, 0.15f * size, LV_RADIUS_CIRCLE, eye, opa);
    }
}

void Painter::finger(float cx, float cy, float press, int opa) {
    const float r = lerp(34, 27, press);
    disc(cx, cy, r, WHITE, (int)(lerp(40, 105, press) * opa / 255));
    ring(cx, cy, r, 3, WHITE, (int)(lerp(110, 230, press) * opa / 255));
}

void Painter::hold_ring(float fill) {
    arc(CX, CY, HOLD_RING_R, HOLD_RING_W, 0, 360, G5);
    if (fill > 0) arc(CX, CY, HOLD_RING_R, HOLD_RING_W, 270, 270 + 360 * std::min(fill, 1.0f), LILAC);
}

namespace {
// Where Painter::answers puts its two buttons round cx: their middles and widths (No, Yes), and their words' letters.
struct AnswersAt {
    const lv_font_t* f;
    float x[2], w[2];
};
AnswersAt answers_at(float cx, const Answers& words) {
    AnswersAt a{};
    for (const lv_font_t* f : {&font_rsvp_38, text_font(), &font_ui_24}) {
        a.f = f;
        const char* s[2] = {words.no, words.yes};
        for (int i = 0; i < 2; i++) {
            lv_point_t sz;
            lv_text_get_size(&sz, s[i], f, 0, 4, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            a.w[i] = std::max(ANSWER_W, sz.x + 2 * ANSWER_PAD);
        }
        if (a.w[0] + ANSWER_GAP + a.w[1] <= ANSWER_ROOM) break;
    }
    const float total = a.w[0] + ANSWER_GAP + a.w[1];
    a.x[0] = cx - total / 2 + a.w[0] / 2;
    a.x[1] = cx + total / 2 - a.w[1] / 2;
    return a;
}
}  // namespace

uint32_t pressed(uint32_t fill) {
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        const int ch = (fill >> sh) & 0xFF;
        out |= (uint32_t)std::lround(ch + (255 - ch) * PRESS_LIGHT) << sh;
    }
    return out;
}

void Painter::answers(float cx, float cy, uint32_t yes, const Answers& words, int down) {
    const AnswersAt a = answers_at(cx, words);
    const uint32_t fill[2] = {G3, yes};
    for (int i = 0; i < 2; i++) {
        const float k = i == down ? 1 - PRESS_SHRINK : 1, w = a.w[i] * k, h = ANSWER_H * k;
        rect(a.x[i] - w / 2, cy - h / 2, w, h, h / 2, i == down ? pressed(fill[i]) : fill[i]);
    }
    text(a.x[0], cy, words.no, WHITE, a.f);
    text(a.x[1], cy, words.yes, yes == RED ? WHITE : BLACK, a.f);
}

int answer_at(float cx, float cy, lv_point_t pt, const Answers& words) {
    if (std::fabs(pt.y - cy) > ANSWER_H / 2 + ANSWER_SLOP) return -1;
    const AnswersAt a = answers_at(cx, words);
    for (int i = 0; i < 2; i++)  // the middle, where both reach, is No's
        if (std::fabs(pt.x - a.x[i]) <= a.w[i] / 2 + ANSWER_SLOP) return i;
    return -1;
}

// ------------------------------------------------------------------ by name ---

void icon(Painter& p, Icon i, float cx, float cy, float size, uint32_t c, uint32_t bg, int opa) {
    const float w = stroke(size);
    switch (i) {
        case Icon::Mic: p.mic(cx, cy, size, c, opa); break;
        case Icon::MicOff: p.mic(cx, cy, size, c, opa, true); break;
        case Icon::Check: p.check(cx, cy, size * 0.8f, w * 1.1f, c, opa); break;
        case Icon::Moon: p.moon(cx, cy, size, c, opa, bg); break;
        case Icon::SleepTimer: p.sleep_timer(cx, cy, size, c, opa); break;
        case Icon::Spark: p.sparkle(cx, cy, size, c, opa); break;
        case Icon::Qr: p.qr(cx, cy, size * 0.94f, c, opa); break;
        case Icon::Gear: p.gear(cx, cy, size / 2, c, opa, bg); break;
        case Icon::Wrench: p.wrench(cx, cy, size, c, opa); break;
        case Icon::Speaker: p.speaker(cx, cy, size, c, opa); break;
        case Icon::Sun: p.sun(cx, cy, size, c, opa); break;
        case Icon::TextSize:  // a smaller T beside a taller one
            p.line(cx - size * 0.44f, cy - size * 0.04f, cx - size * 0.08f, cy - size * 0.04f, w, c, opa);
            p.line(cx - size * 0.26f, cy - size * 0.04f, cx - size * 0.26f, cy + size * 0.38f, w, c, opa);
            p.line(cx - size * 0.04f, cy - size * 0.38f, cx + size * 0.44f, cy - size * 0.38f, w, c, opa);
            p.line(cx + size * 0.20f, cy - size * 0.38f, cx + size * 0.20f, cy + size * 0.38f, w, c, opa);
            break;
        case Icon::Wifi: p.wifi(cx, cy, size, Wifi::Good, c, opa); break;
        case Icon::Power: p.power(cx, cy, size, c, opa); break;
        case Icon::Words:  // lines of text
            for (int k = -1; k <= 1; k++)
                p.line(cx - size * 0.42f, cy + k * size * 0.30f, cx + size * (k == 1 ? 0.10f : 0.42f), cy + k * size * 0.30f, w, c, opa);
            break;
        case Icon::Speed:  // a gauge: half a ring and its needle
            p.arc(cx, cy + size * 0.18f, size * 0.42f, w, 180, 360, c, opa);
            p.line(cx, cy + size * 0.18f, cx + size * 0.24f, cy - size * 0.12f, w, c, opa);
            break;
        case Icon::Voice:  // a voice: five bars, the tallest in the middle
            for (int k = -2; k <= 2; k++) {
                const float h = size * (k == 0 ? 0.46f : k == 1 || k == -1 ? 0.30f : 0.14f);
                p.line(cx + k * size * 0.21f, cy - h, cx + k * size * 0.21f, cy + h, w, c, opa);
            }
            break;
        case Icon::Lock:  // a padlock: the shackle's arch and legs over its body
            p.arc(cx, cy - size * 0.16f, size * 0.22f, w, 180, 360, c, opa, false);
            for (int side = -1; side <= 1; side += 2)
                p.line(cx + side * size * 0.22f, cy - size * 0.16f, cx + side * size * 0.22f, cy, w, c, opa, false);
            p.rect(cx - size * 0.36f, cy - size * 0.04f, size * 0.72f, size * 0.50f, size * 0.10f, c, opa);
            break;
        case Icon::CartAdd: p.cart_add(cx, cy, size, c, opa); break;
        case Icon::Note:  // a quaver: its head a ring, its stem, and the flag
            p.ring(cx - size * 0.16f, cy + size * 0.28f, size * 0.15f, w, c, opa);
            p.line(cx - size * 0.01f + w / 2, cy + size * 0.26f, cx - size * 0.01f + w / 2, cy - size * 0.42f, w, c, opa);
            p.line(cx - size * 0.01f + w / 2, cy - size * 0.42f, cx + size * 0.30f, cy - size * 0.18f, w, c, opa);
            break;
        case Icon::Bot:  // any assistant: outlined robot head, wire antenna, foreground eyes (fades cleanly with alpha)
            p.line(cx, cy - size * 0.44f, cx, cy - size * 0.26f, w, c, opa);
            p.disc(cx, cy - size * 0.46f, w * 0.78f, c, opa);
            p.frame(cx - size * 0.44f, cy - size * 0.26f, size * 0.88f, size * 0.68f, size * 0.18f, w, c, opa);
            p.disc(cx - size * 0.17f, cy + size * 0.08f, w * 0.72f, c, opa);
            p.disc(cx + size * 0.17f, cy + size * 0.08f, w * 0.72f, c, opa);
            break;
        case Icon::Replay:  // most of a ring, with an arrow head
            p.arc(cx, cy, size * 0.38f, w, 300, 600, c, opa);
            p.tri(cx - size * 0.02f, cy - size * 0.56f, cx - size * 0.02f, cy - size * 0.20f, cx + size * 0.20f, cy - size * 0.38f, c, opa);
            break;
        case Icon::Info:  // an "i" in a ring: its dot over its stem
            p.ring(cx, cy, size * 0.44f, w, c, opa);
            p.disc(cx, cy - size * 0.20f, w * 0.75f, c, opa);
            p.line(cx, cy - size * 0.02f, cx, cy + size * 0.22f, w, c, opa);
            break;
    }
}

std::string fit(Painter& p, std::string s, float w, const lv_font_t* f, int space, const char* dots) {
    if (p.text_w(s.c_str(), f, space) <= w) return s;
    while (!s.empty()) {
        s.pop_back();
        while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) s.pop_back();
        if (!s.empty() && (unsigned char)s.back() >= 0xC0) s.pop_back();
        if (p.text_w((s + dots).c_str(), f, space) <= w) break;
    }
    return s + dots;
}

float marquee_shift(float text_w, float room, uint32_t t, uint32_t wait, int rounds) {
    const float over = text_w - room;
    if (over <= 0 || t < wait) return 0;
    const uint32_t slide = (uint32_t)(over * 1000 / MARQUEE_PX_S);
    const uint32_t round = slide + 2 * MARQUEE_REST_MS;  // slide, rest at the end, rest back at the start
    t -= wait;
    if (t >= round * (uint32_t)rounds) return 0;
    t %= round;
    if (t < slide) return over * t / slide;
    return t < slide + MARQUEE_REST_MS ? over : 0;
}

bool marquee_moving(float text_w, float room, uint32_t t, uint32_t wait, int rounds) {
    if (text_w <= room) return false;
    const uint32_t slide = (uint32_t)((text_w - room) * 1000 / MARQUEE_PX_S);
    return t < wait + (slide + 2 * MARQUEE_REST_MS) * (uint32_t)rounds;
}

void marquee_text(Painter& p, float x0, float cy, float room, const std::string& s, float shift, uint32_t c,
                  const lv_font_t* f, int space, const char* dots, int32_t fade) {
    if (shift <= 0) {
        p.text(x0, cy, fit(p, s, room, f, space, dots).c_str(), c, f, 255, -1, space);
        return;
    }
    const float h = (float)text_line_h(f);
    const lv_area_t old = p.clip(p.ox + x0, p.oy + cy - h, p.ox + x0 + room, p.oy + cy + h);
    p.text(x0 - shift, cy, s.c_str(), c, f, 255, -1, space);
    if (fade >= 0) {  // the colour behind, thicker toward each edge that cuts letters
        const bool right = p.text_w(s.c_str(), f, space) - shift > room + 0.5f;
        const int n = (int)MARQUEE_FADE;
        for (int i = 0; i < n; i++) {
            const int opa = 255 * (n - i) / (n + 1);
            p.rect(x0 + i, cy - h / 2, 1, h, 0, (uint32_t)fade, opa);
            if (right) p.rect(x0 + room - 1 - i, cy - h / 2, 1, h, 0, (uint32_t)fade, opa);
        }
    }
    p.unclip(old);
}

namespace {
// Where each letter of s starts (UTF-8), and s.size() last.
std::vector<size_t> letter_starts(const std::string& s) {
    std::vector<size_t> at;
    for (size_t i = 0; i < s.size(); i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) at.push_back(i);
    at.push_back(s.size());
    return at;
}
}  // namespace

std::string fit_ends(Painter& p, const std::string& s, float w, const lv_font_t* f) {
    if (p.text_w(s.c_str(), f) <= w) return s;
    const std::vector<size_t> at = letter_starts(s);
    const std::string dots = "\xE2\x80\xA6";
    std::string best = dots;
    // As many letters as fit, the start's share one more than the end's when they're odd.
    for (size_t n = 1; n < at.size() - 1; n++) {
        const size_t head = (n + 1) / 2, tail = n / 2;
        const std::string t = s.substr(0, at[head]) + dots + s.substr(at[at.size() - 1 - tail]);
        if (p.text_w(t.c_str(), f) > w) break;
        best = t;
    }
    return best;
}

std::string two_lines(Painter& p, const std::string& s, float w, const lv_font_t* f) {
    if (p.text_w(s.c_str(), f) <= w) return s;
    const std::vector<size_t> at = letter_starts(s);
    size_t cut = 1;  // letters on the first line: as many as fit
    while (cut + 1 < at.size() && p.text_w(s.substr(0, at[cut + 1]).c_str(), f) <= w) cut++;
    size_t brk = at[cut], next = brk;
    const size_t sp = s.rfind(' ', brk);
    if (sp != std::string::npos && sp > brk / 2) brk = sp, next = sp + 1;  // after a word, the space dropped
    return s.substr(0, brk) + "\n" + fit_ends(p, s.substr(next), w, f);
}

}  // namespace paint
