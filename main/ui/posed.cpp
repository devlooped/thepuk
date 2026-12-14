// A bot's picture ready-made in its pose (posed.h).
#include "posed.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include "esp_heap_caps.h"
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif

namespace posed {
namespace {

constexpr int SLOTS = 4;             // the page on screen and the one sliding in, two members each at most
constexpr float ROT_STEP = 0.4f;     // degrees: a turn smaller than this isn't remade (under 1 px at a face's edge)
constexpr float SIZE_STEP = 0.6f;    // px of the picture's size
constexpr int MAX_SIDE = 420;        // a pose's buffer is at most this square (530 KB): bigger goes LVGL's way
constexpr uint32_t IDLE_MS = 2000;   // a pose not drawn for this long is its page gone: the buffer goes back

struct Entry {
    bool used = false;
    bool opaque = false;
    uint32_t slot = 0;
    const lv_image_dsc_t* src = nullptr;
    const uint8_t* src_data = nullptr;  // a photo replaced at the same address is another picture
    int bx0 = 0, by0 = 0, bx1 = -1, by1 = -1;  // where src isn't transparent (found once a picture)
    float sx = 0, sy = 0, rot = 0;
    int pvx = 0, pvy = 0;
    int ox = 0, oy = 0;
    uint32_t frame = 0;    // the frame it was last asked for in
    uint32_t at = 0;       // and when (lv_tick_get)
    uint32_t stamp = 0;    // for the least recently used
    uint8_t* buf = nullptr;
    size_t cap = 0;
    lv_image_dsc_t img = {};
};
Entry s_e[SLOTS];
uint32_t s_frame = 1, s_stamp = 0;

inline uint32_t spread(uint32_t c) { return (c | (c << 16)) & 0x07E0F81Fu; }
inline uint16_t pack(uint32_t c) {
    c &= 0x07E0F81Fu;
    return (uint16_t)(c | (c >> 16));
}
inline uint32_t to565(uint32_t argb) { return ((argb >> 8) & 0xF800) | ((argb >> 5) & 0x07E0) | ((argb >> 3) & 0x1F); }
inline uint16_t fade565(uint32_t c, uint32_t a) {
    // Scale RGB565 channels by a/255 onto black (0x0000); (a + 4) >> 3 maps 0..255 to 0..32 with no channel bleed.
    return pack((spread(c) * ((a + 4) >> 3)) >> 5);
}
// Four colours (RGB565) mixed by fu, fv (0..31).
inline uint16_t mix4(uint32_t c00, uint32_t c01, uint32_t c10, uint32_t c11, uint32_t fu, uint32_t fv) {
    const uint32_t top = ((spread(c00) * (32 - fu) + spread(c01) * fu) >> 5) & 0x07E0F81Fu;
    const uint32_t bot = ((spread(c10) * (32 - fu) + spread(c11) * fu) >> 5) & 0x07E0F81Fu;
    return pack((top * (32 - fv) + bot * fv) >> 5);
}

// The part of src that isn't transparent.
void content_box(Entry& e) {
    const lv_image_dsc_t* src = e.src;
    const int w = (int)src->header.w, h = (int)src->header.h;
    const bool argb = src->header.cf == LV_COLOR_FORMAT_ARGB8888;
    const uint8_t* a = argb ? src->data + 3 : src->data + (size_t)w * h * 2;
    const int step = argb ? 4 : 1;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        const uint8_t* row = a + (size_t)y * w * step;
        int l = 0, r = w - 1;
        while (l < w && !row[(size_t)l * step]) l++;
        if (l == w) continue;
        while (!row[(size_t)r * step]) r--;
        x0 = std::min(x0, l), x1 = std::max(x1, r);
        if (y0 == h) y0 = y;
        y1 = y;
    }
    e.bx0 = x0, e.by0 = y0, e.bx1 = x1, e.by1 = y1;
}

// The x's of a row where src coordinate c0 + x * dc (16.16) stays in [lo, hi).
void row_range(int32_t c0, int32_t dc, int32_t lo, int32_t hi, int* xa, int* xb) {
    if (dc == 0) {
        if (c0 < lo || c0 >= hi) *xb = *xa - 1;
        return;
    }
    const double t1 = ((double)lo - c0) / dc, t2 = ((double)hi - 1 - c0) / dc;
    *xa = std::max(*xa, (int)ceil(std::min(t1, t2)));
    *xb = std::min(*xb, (int)floor(std::max(t1, t2)));
}

// src resampled into e's buffer: for each of its pixels, the place in src it comes from (16.16 fixed point), and the
// four pixels round it mixed (bilinear). Only where src has something: the rest of a row is cleared at once. Colour
// is mixed inside the shape; on its edge the most opaque neighbour's colour is taken, so the edge doesn't darken
// toward the transparent black around it. A flat stretch (the four alike) is copied.
bool render(Entry& e) {
#ifdef THEPUK_PROFILE
    profile::Scope prof_scope(3);
#endif
    const lv_image_dsc_t* src = e.src;
    const int w = (int)src->header.w, h = (int)src->header.h;
    if (e.bx1 < e.bx0 || w < 3 || h < 3) return false;
    // The source box sampled: the content and a pixel round it, kept one in from the picture's edge so every
    // pixel's four neighbours are in it.
    const int cx0 = std::max(e.bx0 - 1, 0), cy0 = std::max(e.by0 - 1, 0);
    const int cx1 = std::min(e.bx1 + 1, w - 1), cy1 = std::min(e.by1 + 1, h - 1);
    const float rad = e.rot * 3.14159265f / 180.0f, cs = cosf(rad), sn = sinf(rad);

    // The box the turned, scaled content fills, round the pivot.
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i < 4; i++) {
        const float x = ((i & 1) ? cx1 + 1 : cx0) - e.pvx, y = ((i & 2) ? cy1 + 1 : cy0) - e.pvy;
        const float X = (x * e.sx) * cs - (y * e.sy) * sn, Y = (x * e.sx) * sn + (y * e.sy) * cs;
        minx = std::min(minx, X), maxx = std::max(maxx, X), miny = std::min(miny, Y), maxy = std::max(maxy, Y);
    }
    const int left = (int)floorf(minx) - 1, top = (int)floorf(miny) - 1;  // the buffer's corner, from the pivot
    const int dw = (int)ceilf(maxx) + 1 - left, dh = (int)ceilf(maxy) + 1 - top;
    if (dw < 1 || dh < 1 || dw > MAX_SIDE || dh > MAX_SIDE) return false;
    const size_t need = (size_t)dw * dh * (e.opaque ? 2 : 3);
    if (need > e.cap) {
        heap_caps_free(e.buf);
        e.cap = 0;
        e.buf = (uint8_t*)heap_caps_malloc(need + need / 8, MALLOC_CAP_SPIRAM);  // some room: the next pose is a bit bigger
        if (!e.buf) return false;
        e.cap = need + need / 8;
    }
    uint16_t* dc = (uint16_t*)e.buf;
    uint8_t* da = e.opaque ? nullptr : e.buf + (size_t)dw * dh * 2;
    if (e.opaque) memset(dc, 0, need);  // solid black outside the shape
    else memset(da, 0, (size_t)dw * dh);  // transparent wherever nothing is written (their colours don't matter)

    // From a buffer pixel's centre back to src: undo the turn, then the scale.
    const float ux = cs / e.sx, uy = sn / e.sx;   // src x per buffer x, per buffer y
    const float vx = -sn / e.sy, vy = cs / e.sy;  // src y per buffer x, per buffer y
    const int32_t dux = (int32_t)lroundf(ux * 65536.0f), dvx = (int32_t)lroundf(vx * 65536.0f);
    const int32_t ulo = cx0 << 16, uhi = cx1 << 16, vlo = cy0 << 16, vhi = cy1 << 16;  // (iu, iv) and its +1 inside
    const bool argb = src->header.cf == LV_COLOR_FORMAT_ARGB8888;
    const uint32_t* s32 = (const uint32_t*)src->data;
    const uint16_t* sc = (const uint16_t*)src->data;
    const uint8_t* sa = src->data + (size_t)w * h * 2;
    for (int y = 0; y < dh; y++) {
        const float fx = left + 0.5f, fy = top + y + 0.5f;
        const int32_t u0 = (int32_t)lroundf((e.pvx + fx * ux + fy * uy - 0.5f) * 65536.0f);
        const int32_t v0 = (int32_t)lroundf((e.pvy + fx * vx + fy * vy - 0.5f) * 65536.0f);
        int xa = 0, xb = dw - 1;
        row_range(u0, dux, ulo, uhi, &xa, &xb);
        row_range(v0, dvx, vlo, vhi, &xa, &xb);
        if (xa > xb) continue;
        int32_t u = u0 + xa * dux, v = v0 + xa * dvx;
        uint16_t* oc = dc + (size_t)y * dw;
        uint8_t* oa = da ? da + (size_t)y * dw : nullptr;
        if (argb) {
            for (int x = xa; x <= xb; x++, u += dux, v += dvx) {
                const uint32_t* p = s32 + (size_t)(v >> 16) * w + (u >> 16);
                const uint32_t p00 = p[0], p01 = p[1], p10 = p[w], p11 = p[w + 1];
                if ((p00 & p01 & p10 & p11) >> 24 == 255) {  // inside the shape
                    if (p00 == p01 && p00 == p10 && p00 == p11) oc[x] = (uint16_t)to565(p00);
                    else oc[x] = mix4(to565(p00), to565(p01), to565(p10), to565(p11), ((uint32_t)u >> 11) & 31, ((uint32_t)v >> 11) & 31);
                    if (oa) oa[x] = 255;
                    continue;
                }
                if (!((p00 | p01 | p10 | p11) >> 24)) continue;
                const uint32_t fu = ((uint32_t)u >> 11) & 31, fv = ((uint32_t)v >> 11) & 31;
                const uint32_t a00 = p00 >> 24, a01 = p01 >> 24, a10 = p10 >> 24, a11 = p11 >> 24;
                const uint32_t a = ((a00 * (32 - fu) + a01 * fu) * (32 - fv) + (a10 * (32 - fu) + a11 * fu) * fv) >> 10;
                if (!a) continue;
                uint32_t best = a00, pick = p00;
                if (a01 > best) best = a01, pick = p01;
                if (a10 > best) best = a10, pick = p10;
                if (a11 > best) pick = p11;
                const uint32_t c = to565(pick);
                if (oa) {
                    oc[x] = (uint16_t)c;
                    oa[x] = (uint8_t)a;
                } else {
                    oc[x] = fade565(c, a);
                }
            }
        } else {
            for (int x = xa; x <= xb; x++, u += dux, v += dvx) {
                const size_t at = (size_t)(v >> 16) * w + (u >> 16);
                const uint32_t a00 = sa[at], a01 = sa[at + 1], a10 = sa[at + w], a11 = sa[at + w + 1];
                if ((a00 & a01 & a10 & a11) == 255) {  // inside the shape
                    const uint32_t c00 = sc[at], c01 = sc[at + 1], c10 = sc[at + w], c11 = sc[at + w + 1];
                    if (c00 == c01 && c00 == c10 && c00 == c11) oc[x] = (uint16_t)c00;
                    else oc[x] = mix4(c00, c01, c10, c11, ((uint32_t)u >> 11) & 31, ((uint32_t)v >> 11) & 31);
                    if (oa) oa[x] = 255;
                    continue;
                }
                if (!(a00 | a01 | a10 | a11)) continue;
                const uint32_t fu = ((uint32_t)u >> 11) & 31, fv = ((uint32_t)v >> 11) & 31;
                const uint32_t a = ((a00 * (32 - fu) + a01 * fu) * (32 - fv) + (a10 * (32 - fu) + a11 * fu) * fv) >> 10;
                if (!a) continue;
                uint32_t best = a00;
                size_t pick = at;
                if (a01 > best) best = a01, pick = at + 1;
                if (a10 > best) best = a10, pick = at + w;
                if (a11 > best) pick = at + w + 1;
                if (oa) {
                    oc[x] = sc[pick];
                    oa[x] = (uint8_t)a;
                } else {
                    oc[x] = fade565(sc[pick], a);
                }
            }
        }
    }
    e.ox = left;
    e.oy = top;
    e.img = {};
    e.img.header.magic = LV_IMAGE_HEADER_MAGIC;
    e.img.header.cf = e.opaque ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_RGB565A8;
    e.img.header.w = (uint32_t)dw;
    e.img.header.h = (uint32_t)dh;
    e.img.header.stride = (uint32_t)dw * 2;
    e.img.data_size = (uint32_t)need;
    e.img.data = e.buf;
    return true;
}

// e takes this picture in this pose.
bool pose(Entry& e, const lv_image_dsc_t* src, float sx, float sy, float rot, int pvx, int pvy, bool opaque) {
    if (e.src != src || e.src_data != src->data) {
        e.src = src, e.src_data = src->data;
        content_box(e);
    }
    e.opaque = opaque;
    e.sx = sx, e.sy = sy, e.rot = rot, e.pvx = pvx, e.pvy = pvy;
    return render(e);
}

// The pose goes, and its buffer with it, up to 280 KB. The next page that needs one makes it again.
void drop(Entry& e) {
    e.used = false;
    e.src = nullptr;
    heap_caps_free(e.buf);
    e.buf = nullptr;
    e.cap = 0;
}

}  // namespace

// A pose is kept only while something draws it. The page that slid away left its own behind: two of them held
// 260 KB after a look at three bots, which the next call didn't find (2026-12-03).
void next_frame() {
    s_frame++;
    for (Entry& e : s_e)
        if (e.buf && lv_tick_elaps(e.at) > IDLE_MS) drop(e);
}

// The pages are other ones now (another roster, another assistant). Kept, the four poses held over a megabyte of
// PSRAM after a few swipes between bots, whatever assistant was on the screen after: with ChatGPT's sphere beside
// them a puck had 209 KB left, and no call could start (2026-12-02).
void clear() {
    for (Entry& e : s_e) drop(e);
}

bool pose_into(const lv_image_dsc_t* src, float sx, float sy, float rot, int pvx, int pvy, uint8_t** buf, size_t* cap,
               lv_image_dsc_t* img, int* ox, int* oy) {
    if (!src || sx <= 0.01f || sy <= 0.01f) return false;
    if (src->header.cf != LV_COLOR_FORMAT_RGB565A8 && src->header.cf != LV_COLOR_FORMAT_ARGB8888) return false;
    Entry e;
    e.buf = *buf, e.cap = *cap;
    const bool ok = pose(e, src, sx, sy, rot, pvx, pvy, false);
    *buf = e.buf, *cap = e.cap;  // grown, or gone with no memory for it
    if (!ok) return false;
    *img = e.img, *ox = e.ox, *oy = e.oy;
    return true;
}

bool warm(uint32_t slot, const lv_image_dsc_t* src, bool opaque_on_black) {
    if (!src) return true;
    for (Entry& c : s_e) {
        if (c.used && c.slot == slot && c.src == src && c.src_data == src->data && c.opaque == opaque_on_black && c.buf) {
            c.at = lv_tick_get();
            return true;
        }
    }
    return false;
}

const lv_image_dsc_t* get(uint32_t slot, const lv_image_dsc_t* src, float sx, float sy, float rot, int pvx, int pvy,
                          int* ox, int* oy, bool opaque_on_black) {
    if (!src || sx <= 0.01f || sy <= 0.01f) return nullptr;
    if (src->header.cf != LV_COLOR_FORMAT_RGB565A8 && src->header.cf != LV_COLOR_FORMAT_ARGB8888) return nullptr;
    Entry* e = nullptr;
    for (Entry& c : s_e)
        if (c.used && c.slot == slot) e = &c;
    if (e) {
        const bool same_picture =
            e->src == src && e->src_data == src->data && e->pvx == pvx && e->pvy == pvy && e->opaque == opaque_on_black;
        if (same_picture && e->frame == s_frame) {  // this frame's already: its earlier strips show this one
        } else {
            const float w = (float)src->header.w, h = (float)src->header.h;
            const bool moved = fabsf(rot - e->rot) > ROT_STEP || fabsf(sx - e->sx) * w > SIZE_STEP ||
                               fabsf(sy - e->sy) * h > SIZE_STEP;
            if (!same_picture || moved) {
                if (e->frame == s_frame) return nullptr;  // another picture in a buffer this frame is drawing from
                if (!pose(*e, src, sx, sy, rot, pvx, pvy, opaque_on_black)) {
                    e->used = false;
                    return nullptr;
                }
            }
        }
    } else {
        // A free buffer, or the one unused the longest that this frame isn't drawing from.
        for (Entry& c : s_e)
            if (!c.used && (!e || c.cap > e->cap)) e = &c;
        if (!e)
            for (Entry& c : s_e)
                if (c.frame != s_frame && (!e || c.stamp < e->stamp)) e = &c;
        if (!e) return nullptr;
        e->used = true, e->slot = slot;
        if (!pose(*e, src, sx, sy, rot, pvx, pvy, opaque_on_black)) {
            e->used = false;
            return nullptr;
        }
    }
    e->frame = s_frame;
    e->at = lv_tick_get();
    e->stamp = ++s_stamp;
    *ox = e->ox;
    *oy = e->oy;
    return &e->img;
}

}  // namespace posed
