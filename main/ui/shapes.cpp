#include "shapes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdint.h>
#include <vector>
#include "esp_heap_caps.h"

// Generated from the Grok Bot avatar engine by tools/avatars (not shipped in the repo). Without it (or when
// THEPUK_NO_APP_AVATARS is set), app shapes fall back to the nearest built-in shape.
#if !defined(THEPUK_NO_APP_AVATARS) && __has_include("avatar_shapes.inc")
#include "avatar_shapes.inc"
#endif
// A file generated before the rename says GROKPUK_AVATARS (it isn't in git, so old copies stay around: this PC's,
// the NAS's). Without this, every bot was drawn as a plain circle in its colour.
#if defined(GROKPUK_AVATARS) && !defined(THEPUK_AVATARS)
#define THEPUK_AVATARS 1
#endif

namespace {

struct V2 {
    float x, y;
};
inline float len(V2 v) { return std::sqrt(v.x * v.x + v.y * v.y); }
inline float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline float sgn(float v) { return v < 0 ? -1.0f : (v > 0 ? 1.0f : 0.0f); }

float sd_round_box(V2 p, float half, float r) {
    V2 q{std::fabs(p.x) - (half - r), std::fabs(p.y) - (half - r)};
    V2 m{std::max(q.x, 0.0f), std::max(q.y, 0.0f)};
    return len(m) + std::min(std::max(q.x, q.y), 0.0f) - r;
}

// Inigo Quilez's isosceles triangle, apex at origin, opening towards +y.
float sd_tri_iso(V2 p, V2 q) {
    p.x = std::fabs(p.x);
    float t = std::clamp(dot(p, q) / dot(q, q), 0.0f, 1.0f);
    V2 a{p.x - q.x * t, p.y - q.y * t};
    float u = std::clamp(p.x / q.x, 0.0f, 1.0f);
    V2 b{p.x - q.x * u, p.y - q.y};
    float s = -sgn(q.y);
    float d0 = std::min(dot(a, a), dot(b, b));
    float d1 = std::min(s * (p.x * q.y - p.y * q.x), s * (p.y - q.y));
    return -std::sqrt(d0) * sgn(d1);
}

float sd_hexagon(V2 p, float r) {
    const float kx = -0.866025404f, ky = 0.5f, kz = 0.577350269f;
    p.x = std::fabs(p.x);
    p.y = std::fabs(p.y);
    float d = 2.0f * std::min(kx * p.x + ky * p.y, 0.0f);
    p.x -= d * kx;
    p.y -= d * ky;
    p.x -= std::clamp(p.x, -kz * r, kz * r);
    p.y -= r;
    return len(p) * sgn(p.y);
}

float sdf(Shape s, V2 p) {
    switch (s) {
        case Shape::Square:
            return sd_round_box(p, 0.86f, 0.36f);
        case Shape::Triangle: {
            const float r = 0.26f;
            return sd_tri_iso({p.x, p.y + 0.66f}, {0.74f, 1.30f}) - r;
        }
        case Shape::Hexagon:
            // Pointy-top hexagon: swap axes of the flat-top SDF.
            return sd_hexagon({p.y, p.x}, 0.72f) - 0.16f;
        case Shape::Pill: {
            V2 q{p.x, p.y - std::clamp(p.y, -0.36f, 0.36f)};
            return len(q) - 0.58f;
        }
        case Shape::Diamond: {
            const float c = 0.70710678f;
            V2 r{(p.x - p.y) * c, (p.x + p.y) * c};
            return sd_round_box(r, 0.66f, 0.20f);
        }
        default:
            return len(p) - 0.94f;
    }
}

struct Entry {
    lv_image_dsc_t dsc;
};

#ifdef THEPUK_AVATARS
// Even-odd fill of one avatar part, composited over px (straight-alpha ARGB8888).
void fill_part(uint8_t* px, int n, const av::Part& part, uint32_t rgb) {
    constexpr int SUB = 4;
    std::vector<float> cov(n), xs;
    const float k = n / (2.0f * av::SPAN);
    const uint8_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    for (int y = 0; y < n; y++) {
        std::fill(cov.begin(), cov.end(), 0.0f);
        bool any = false;
        for (int sy = 0; sy < SUB; sy++) {
            const float fy = (y + (sy + 0.5f) / SUB) / k - av::SPAN;
            xs.clear();
            for (int ri = 0; ri < part.nrings; ri++) {
                const av::Ring& ring = av::RINGS[part.ring0 + ri];
                const float* p = av::PTS + ring.off * 2;
                for (int i = 0; i < ring.n; i++) {
                    const int j = (i + 1) % ring.n;
                    const float y0 = p[i * 2 + 1], y1 = p[j * 2 + 1];
                    if ((y0 <= fy) == (y1 <= fy)) continue;
                    const float x0 = p[i * 2], x1 = p[j * 2];
                    xs.push_back((x0 + (fy - y0) / (y1 - y0) * (x1 - x0) + av::SPAN) * k);
                }
            }
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2) {
                const float a = std::max(0.0f, xs[i]), e = std::min((float)n, xs[i + 1]);
                for (int x = (int)a; x < n && x < e; x++) {
                    const float o = std::min(e, x + 1.0f) - std::max(a, (float)x);
                    if (o > 0) {
                        cov[x] += o / SUB;
                        any = true;
                    }
                }
            }
        }
        if (!any) continue;
        for (int x = 0; x < n; x++) {
            const float sa = std::min(cov[x], 1.0f);
            if (sa <= 0) continue;
            uint8_t* o = px + (y * n + x) * 4;
            const float da = o[3] / 255.0f, oa = sa + da * (1 - sa);
            auto mixc = [&](uint8_t s, uint8_t d) { return (uint8_t)((s * sa + d * da * (1 - sa)) / oa + 0.5f); };
            o[0] = mixc(b, o[0]);
            o[1] = mixc(g, o[1]);
            o[2] = mixc(r, o[2]);
            o[3] = (uint8_t)(oa * 255.0f + 0.5f);
        }
    }
}
#endif
std::map<uint64_t, Entry*> s_cache;

}  // namespace

namespace shapes {

const lv_image_dsc_t* body(Shape shape, uint32_t rgb) {
    uint64_t key = ((uint64_t)shape << 32) | (rgb & 0xFFFFFF);
    auto it = s_cache.find(key);
    if (it != s_cache.end()) return &it->second->dsc;

    const int n = IMG_SIZE;
    uint8_t* px = (uint8_t*)heap_caps_malloc(n * n * 4, MALLOC_CAP_SPIRAM);
    if (!px) return nullptr;
#ifdef THEPUK_AVATARS
    if (is_app_shape(shape)) {
        memset(px, 0, n * n * 4);
        const av::ShapeDef& sd = av::SHAPES[app_shape_index(shape)];
        if (sd.pinned >= 0) rgb = av::COLORS[sd.pinned].rgb;
        for (int i = 0; i < sd.nparts; i++) {
            const av::Part& part = av::PARTS[sd.part0 + i];
            fill_part(px, n, part, part.rgb == 0xFFFFFFFFu ? rgb : part.rgb);
        }
    } else
#endif
    {
    shape = bots::legacy_shape(shape);
    const uint8_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    const float px_size = 2.0f / n;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            V2 p{(x + 0.5f) * px_size - 1.0f, (y + 0.5f) * px_size - 1.0f};
            float d = sdf(shape, p);
            float a = std::clamp(0.5f - d / px_size, 0.0f, 1.0f);
            uint8_t* o = px + (y * n + x) * 4;
            o[0] = b;
            o[1] = g;
            o[2] = r;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    }
    Entry* e = new Entry();
    e->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    e->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    e->dsc.header.w = n;
    e->dsc.header.h = n;
    e->dsc.header.stride = n * 4;
    e->dsc.data_size = n * n * 4;
    e->dsc.data = px;
    s_cache[key] = e;
    return &e->dsc;
}

// Every body made was kept for good: after a look at Grok Bot's three bots, a third of a megabyte stayed with them
// whatever assistant was on the screen after, and with what the other assistants left the same way Grok Bot's calls
// had no memory to start (2026-12-02, found by who had asked for each block still in use).
void keep(const std::vector<std::pair<Shape, uint32_t>>& used) {
    for (auto it = s_cache.begin(); it != s_cache.end();) {
        bool stays = false;
        for (const auto& u : used) {
            if (it->first == (((uint64_t)u.first << 32) | (u.second & 0xFFFFFF))) {
                stays = true;
                break;
            }
        }
        if (stays) {
            ++it;
            continue;
        }
        Entry* e = it->second;
        heap_caps_free((void*)e->dsc.data);  // LVGL keeps no copy (its image cache is off, and the pixels are used as is)
        delete e;
        it = s_cache.erase(it);
    }
}

float span(Shape shape) {
#ifdef THEPUK_AVATARS
    if (is_app_shape(shape)) return av::SPAN;
#endif
    (void)shape;
    return 1.0f;
}

void reach(Shape shape, float* top, float* bottom) {
    *top = -1.0f;
    *bottom = 1.0f;
#ifdef THEPUK_AVATARS
    if (!is_app_shape(shape)) return;
    static float s_reach[APP_SHAPE_COUNT][2];
    static bool s_done = false;
    if (!s_done) {
        for (int si = 0; si < APP_SHAPE_COUNT; si++) {
            const av::ShapeDef& sd = av::SHAPES[si];
            float lo = 0, hi = 0;
            for (int i = 0; i < sd.nparts; i++) {
                const av::Part& part = av::PARTS[sd.part0 + i];
                for (int ri = 0; ri < part.nrings; ri++) {
                    const av::Ring& ring = av::RINGS[part.ring0 + ri];
                    for (int j = 0; j < ring.n; j++) {
                        const float y = av::PTS[(ring.off + j) * 2 + 1];
                        lo = std::min(lo, y);
                        hi = std::max(hi, y);
                    }
                }
            }
            s_reach[si][0] = lo;
            s_reach[si][1] = hi;
        }
        s_done = true;
    }
    *top = s_reach[app_shape_index(shape)][0];
    *bottom = s_reach[app_shape_index(shape)][1];
#else
    (void)shape;
#endif
}

uint32_t body_color(Shape shape, uint32_t rgb) {
#ifdef THEPUK_AVATARS
    if (is_app_shape(shape) && av::SHAPES[app_shape_index(shape)].pinned >= 0)
        return av::COLORS[av::SHAPES[app_shape_index(shape)].pinned].rgb;
#endif
    (void)shape;
    return rgb;
}

std::string avatars_json() {
#ifdef THEPUK_AVATARS
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"span\":%d,\"shapes\":{", (int)lroundf(av::SPAN * 100));
    std::string out = buf;
    for (int s = 0; s < av::NUM_SHAPES; s++) {
        const av::ShapeDef& sd = av::SHAPES[s];
        out += s ? ",\"" : "\"";
        out += sd.name;
        out += "\":{\"p\":[";
        for (int i = 0; i < sd.nparts; i++) {
            const av::Part& part = av::PARTS[sd.part0 + i];
            if (part.rgb == 0xFFFFFFFFu) buf[0] = 0;
            else snprintf(buf, sizeof(buf), "#%06lX", (unsigned long)part.rgb);
            out += i ? ",[\"" : "[\"";
            out += buf;
            out += "\",\"";
            for (int ri = 0; ri < part.nrings; ri++) {
                const av::Ring& ring = av::RINGS[part.ring0 + ri];
                const float* p = av::PTS + ring.off * 2;
                for (int k = 0; k < ring.n; k++) {
                    snprintf(buf, sizeof(buf), "%c%d %d", k ? 'L' : 'M', (int)lroundf(p[k * 2] * 100),
                             (int)lroundf(p[k * 2 + 1] * 100));
                    out += buf;
                }
                out += 'Z';
            }
            out += "\"]";
        }
        snprintf(buf, sizeof(buf), "],\"e\":[%d,%d,%d,%d,%d]", (int)lroundf(sd.eye_x * 100), (int)lroundf(sd.eye_y * 100),
                 (int)lroundf(sd.eye_dx * 100), (int)lroundf(sd.eye_w * 100), (int)lroundf(sd.eye_h * 100));
        out += buf;
        if (sd.pinned >= 0) {
            snprintf(buf, sizeof(buf), ",\"pin\":\"#%06lX\"", (unsigned long)av::COLORS[sd.pinned].rgb);
            out += buf;
        }
        out += '}';
    }
    out += "}}";
    return out;
#else
    return "{}";
#endif
}

EyeLayout eyes(Shape shape) {
#ifdef THEPUK_AVATARS
    if (is_app_shape(shape)) {
        const av::ShapeDef& sd = av::SHAPES[app_shape_index(shape)];
        return {sd.eye_w * 0.5f, sd.eye_h * 0.5f, sd.eye_x, sd.eye_y * 0.5f, sd.eye_dx, 0.0f};
    }
#endif
    switch (bots::legacy_shape(shape)) {
        case Shape::Circle:
            return {0.20f, 0.15f, 0.27f, 0.06f, -0.13f, 0.07f};  // Pasha: wide ovals, looking down-left
        case Shape::Square:
            return {0.13f, 0.25f, 0.25f, 0.07f, -0.02f, 0.03f};  // Gearhead: tall ovals
        case Shape::Triangle:
            return {0.12f, 0.21f, 0.23f, 0.20f, 0.0f, 0.0f};    // Nomad: low tall ovals
        case Shape::Pill:
            return {0.13f, 0.20f, 0.24f, 0.0f, 0.0f, 0.0f};
        default:
            return {0.13f, 0.22f, 0.26f, 0.05f, 0.0f, 0.0f};
    }
}

}  // namespace shapes
