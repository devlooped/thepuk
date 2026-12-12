#include "alive.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "charge.h"  // ui::avatar_spot
#include "paint.h"
#include "shapes.h"  // font_ui_24
#include "ui.h"
#include "ui_parts.h"

// ui.h set_alive says what it does and when; the times are here. The scenarios are the design page's (doc/design/alive),
// four of them: knocking, humming, the bot next door, dreams. Its mood is two things the puk knows without asking:
// how long since anyone was near it (a touch, a conversation) and the time of day.

namespace {

using namespace paint;

constexpr uint32_t MIN_MS = 60000;
// Knocking: alone this long on the cable, by day; not again for two hours, at most three a day.
constexpr uint32_t KNOCK_ALONE = 45 * MIN_MS, KNOCK_EVERY = 120 * MIN_MS;
constexpr int KNOCKS_A_DAY = 3;
// Humming: on the cable, by day, untouched a minute, with company in the last three hours; not again for 90 minutes.
// Each second it may, a chance in 40: some ten seconds to a few minutes after.
constexpr uint32_t HUM_QUIET = MIN_MS, HUM_COMPANY = 180 * MIN_MS, HUM_EVERY = 90 * MIN_MS;
constexpr float HUM_CHANCE = 1.0f / 40;
// The bot next door: not shown for three days, it peeks in after 15 s untouched; the same bot not again for 12 hours.
constexpr uint32_t PEEK_QUIET = 15000, PEEK_AGAIN = 12 * 60 * MIN_MS, THRILL_WITHIN = 12000;
constexpr int PEEK_DAYS = 3;
constexpr int DAY_FROM = 9, DAY_TO = 21;  // its day: 9:00 to 21:00

constexpr float KNOCK_S = 10, LIT_S = 0.9f, PEEK_S = 6.2f, THRILL_S = 1.4f, SHY_S = 2.8f, STRETCH_S = 1.2f;
constexpr float KNOCKS[] = {0.7f, 0.95f, 1.2f, 2.7f, 2.95f, 3.2f};
constexpr float RING_S = 0.6f, DREAM_ITEM_S = 3.4f, Z_EVERY = 1.7f, Z_S = 2.4f;
constexpr float PEEK_FACE = 150;  // the bot next door's face, as the tutorial shows it at the edge
constexpr uint32_t NOTE_C = 0xC9C3FF, BUBBLE_C = 0xEBE8FA, ICON_C = 0x3A3550, BLUSH_C = 0xFF7A9A;

enum class Act : uint8_t { None, Knock, Lit, Hum, Shy, Peek, Thrilled, Dream, Stretch };
enum class Item : uint8_t { Heart, Call, Knock, Peek, Hum };  // the diary: what its dreams show

lv_obj_t* s_obj = nullptr;
ui::Alive s_cfg;
Act s_act = Act::None;
uint32_t s_at = 0;     // when it started (lv_tick)
float s_t = 0;         // its time at the last tick: every strip drawn till the next is of that time
uint32_t s_fired = 0;  // the moments of it that played their sound, a bit each
int s_dir = 1, s_peer = -1;  // the bot next door: its side (1 the next page, -1 the one before) and its page

uint32_t s_touch = 0, s_company = 0;  // the last touch; the last touch or conversation
uint32_t s_knock_at = 0, s_hum_at = 0, s_heart_at = 0;
bool s_knocked = false, s_hummed = false, s_hearted = false;
int s_knocks_today = 0, s_hour = -1;
bool s_want_knock = false;  // the screen was asked on for a knock
uint32_t s_want_at = 0, s_decide_at = 0, s_swallow_until = 0;
bool s_dream = false;
std::vector<uint32_t> s_peeked;  // per page: when its bot last peeked in (0: never)
int s_thrill_page = -1;
uint32_t s_thrill_until = 0;
std::vector<Item> s_diary;
uint32_t s_rng = 0x2545F491u;

struct Note {
    float at, d, f;
};
Note s_notes[10];
int s_nnotes = 0;
float s_hum_s = 0;

lv_area_t s_area{};  // what it drew last
bool s_area_on = false;

float rnd() {
    s_rng ^= s_rng << 13, s_rng ^= s_rng >> 17, s_rng ^= s_rng << 5;
    return (s_rng >> 8) / 16777216.0f;
}
float secs() { return lv_tick_elaps(s_at) / 1000.0f; }
// 0 -> 1 over `in` s, 1 -> 0 over the last `out` s of len.
float env(float t, float len, float in, float out) { return std::clamp(std::min(t / in, (len - t) / out), 0.0f, 1.0f); }
bool day() { return s_cfg.hour >= DAY_FROM && s_cfg.hour < DAY_TO; }
void sound(int code) {
    if (s_cfg.sounds && ui::callbacks().on_alive_sound) ui::callbacks().on_alive_sound(code);
}
void sound(ui::AliveSound s) { sound((int)s); }
void note(const Note& n) { sound(ui::ALIVE_NOTE | std::min(2047, (int)n.f) | std::min(511, (int)(n.d * 900)) << 11); }
bool once(int bit) {
    if (s_fired & (1u << bit)) return false;
    s_fired |= 1u << bit;
    return true;
}
void remember(Item i) {
    s_diary.push_back(i);
    if (s_diary.size() > 6) s_diary.erase(s_diary.begin());
}

float length(Act a) {
    switch (a) {
        case Act::Knock: return KNOCK_S;
        case Act::Lit: return LIT_S;
        case Act::Hum: return s_hum_s + 0.4f;
        case Act::Shy: return SHY_S;
        case Act::Peek: return PEEK_S;
        case Act::Thrilled: return THRILL_S;
        case Act::Stretch: return STRETCH_S;
        default: return 1e9f;  // a dream lasts till it wakes
    }
}

void show(bool on) {
    if (!s_obj) return;
    if (on) lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
}

void redraw(const lv_area_t* now) {
    if (!s_obj) return;
    if (s_area_on) lv_obj_invalidate_area(s_obj, &s_area);
    s_area_on = now != nullptr;
    if (now) {
        s_area = *now;
        lv_obj_invalidate_area(s_obj, &s_area);
    }
}

// A tune of its own for each bot, from its page's colour: ten notes of a major pentatonic, back home at the end,
// slower when the night is near.
void make_tune() {
    const ui::Spot sp = ui::avatar_spot();
    uint32_t h = sp.color * 2654435761u;
    static const int SCALE[6] = {0, 2, 4, 7, 9, 12};
    const float base = 392.0f * std::pow(2.0f, ((int)(h % 7) - 3) / 12.0f);  // about G4
    const float nd = (s_cfg.hour >= 19 || (s_cfg.hour >= 0 && s_cfg.hour < 9)) ? 0.42f : 0.32f;
    int idx = 2;
    float at = 0;
    s_nnotes = 10;
    for (int i = 0; i < s_nnotes; i++) {
        h = h * 1103515245u + 12345u;
        static const int STEP[5] = {-2, -1, 1, 1, 2};
        idx = i == 9 ? 0 : std::clamp(idx + STEP[(h >> 16) % 5], 0, 5);
        const float d = (i % 4 == 3 || i == 9 ? 2 : 1) * nd;
        s_notes[i] = {at, d, base * std::pow(2.0f, SCALE[idx] / 12.0f)};
        at += d;
    }
    s_hum_s = at;
}

void start(Act a) {
    s_act = a;
    s_at = lv_tick_get();
    s_t = 0;
    s_fired = 0;
    if (a == Act::Hum) make_tune();
    show(true);
}

void finish() {
    const Act a = s_act;
    s_act = Act::None;
    if (a == Act::Knock) remember(Item::Knock);
    if (a == Act::Hum) remember(Item::Hum);
    if (a == Act::Peek) {
        remember(Item::Peek);
        s_thrill_page = s_peer;
        s_thrill_until = lv_tick_get() + THRILL_WITHIN;
    }
    if (a == Act::Dream) s_dream = false;
    show(false);
    redraw(nullptr);
}

// The page next to this one whose bot hasn't been shown for days, and hasn't peeked in lately; -1: none.
int neglected(uint32_t now, int* dir) {
    const int n = ui::page_count(), me = ui::page();
    if (n < 2 || (int)s_cfg.unseen.size() != n) return -1;
    int best = -1, most = PEEK_DAYS - 1;
    for (int d : {1, -1}) {
        const int i = (me + d + n) % n;
        if (i == me) continue;
        const uint16_t u = s_cfg.unseen[i];
        if (u == ui::Alive::NEVER || u <= most) continue;
        if (s_peeked[i] && now - s_peeked[i] < PEEK_AGAIN) continue;
        best = i, most = u, *dir = d;
    }
    return best;
}

void decide(uint32_t now) {
    if (s_cfg.hour >= 0) {
        if (s_hour >= 0 && s_cfg.hour < s_hour) {  // past midnight: a new day, a new diary
            s_diary.clear();
            s_knocks_today = 0;
        }
        s_hour = s_cfg.hour;
    }
    if (!s_cfg.on || !ui::home_quiet() || s_act != Act::None) return;
    const bool dim = ui::screen_dimmed();
    if (s_want_knock) {  // the screen it asked on for a knock
        if (!dim) start(Act::Knock);
        if (!dim || now - s_want_at > 3000) s_want_knock = false;
        return;
    }
    if (s_cfg.cable && day() && now - s_company >= KNOCK_ALONE && (!s_knocked || now - s_knock_at >= KNOCK_EVERY) &&
        s_knocks_today < KNOCKS_A_DAY) {
        s_knocked = true;
        s_knock_at = now;
        s_knocks_today++;
        if (!dim) return start(Act::Knock);
        s_want_knock = true;
        s_want_at = now;
        if (ui::callbacks().on_alive_wake) ui::callbacks().on_alive_wake();
        return;
    }
    if (s_dream) return;
    if (s_cfg.cable && day() && now - s_touch >= HUM_QUIET && now - s_company <= HUM_COMPANY &&
        (!s_hummed || now - s_hum_at >= HUM_EVERY) && rnd() < HUM_CHANCE) {
        s_hummed = true;
        s_hum_at = now;
        return start(Act::Hum);
    }
    if (!dim && now - s_touch >= PEEK_QUIET) {
        if ((s_peer = neglected(now, &s_dir)) >= 0) {
            s_peeked[s_peer] = now;
            start(Act::Peek);
        }
    }
}

// The face's motion for each.
alive::Fx motion(float t) {
    alive::Fx f;
    switch (s_act) {
        case Act::Knock: {
            const float come = ease(seg(t, 0, 0.5f)) * (1 - ease(seg(t, 6.6f, 7.4f)));
            f.grow = 0.2f * come, f.dy = 14 * come;  // up to the glass
            f.lx = 0, f.ly = 0.05f, f.look = come;
            for (float k : KNOCKS)
                if (t >= k) {  // each knock shakes it
                    const float e = std::exp(-(t - k) / 0.05f);
                    f.dx += std::sin(t * 90) * 4 * e, f.dy += std::cos(t * 77) * 2 * e;
                }
            if (t >= 3.6f && t < 6.4f) f.dy -= 6 * std::fabs(std::sin(t * 6));  // a wave, bouncing
            const float sulk = ease(seg(t, 6.6f, 7.6f)) * (1 - ease(seg(t, 9, 10)));
            f.dx += 42 * sulk, f.dy += 18 * sulk, f.tilt = 6 * sulk;
            if (sulk > 0) f.lx = 0.12f, f.ly = 0.04f, f.look = sulk, f.shut = 0.35f * sulk;
            break;
        }
        case Act::Lit:
        case Act::Thrilled: {
            const float len = s_act == Act::Lit ? LIT_S : THRILL_S, hop = s_act == Act::Lit ? len : 0.45f;
            const float b = std::fabs(std::sin(PI * std::fmod(t, hop) / hop)) * env(t, len, 0.05f, 0.25f);
            f.grow = 0.07f * b, f.dy = -12 * b;
            break;
        }
        case Act::Hum: {
            f.tilt = std::sin(t * 2.2f) * 3, f.shut = 0.45f;
            for (int i = 0; i < s_nnotes; i++)
                if (t >= s_notes[i].at && t < s_notes[i].at + s_notes[i].d)
                    f.dy = -3 * std::sin(PI * (t - s_notes[i].at) / s_notes[i].d);
            break;
        }
        case Act::Shy: {
            const float k = env(t, SHY_S, 0.15f, 0.6f);
            f.shut = t < 1.3f ? 1 : 0.4f;
            f.lx = t < 1.7f ? -0.12f : -0.03f, f.ly = 0.05f, f.look = k;
            f.grow = -0.07f * k, f.dy = 6 * k;
            break;
        }
        case Act::Peek: {
            if (t > 1) {
                f.lx = (t < 2.4f ? 0.12f : t < 3.8f ? 0 : 0.07f) * s_dir;
                f.ly = t < 2.4f ? 0 : 0.05f;
                f.look = 1 - ease(seg(t, 5.3f, 6.2f));
                f.dx = -s_dir * 10 * ease(seg(t, 1, 1.6f)) * f.look;
            }
            break;
        }
        case Act::Dream:
            f.dx = std::sin(t / 7) * 22, f.dy = std::cos(t / 9) * 12, f.shut = 1;
            break;
        case Act::Stretch: {
            const float k = std::sin(PI * std::min(1.0f, t / STRETCH_S));
            f.grow = 0.08f * k, f.dy = -6 * k, f.shut = 1 - ease(seg(t, 0, 0.5f));
            break;
        }
        default: break;
    }
    return f;
}

// --------------------------------------------------------------------------------------------------- drawing ---

void hand(Painter& p, float x, float y, float r, uint32_t c) {
    p.disc(x, y, r + 2, 0x000000, 120);
    p.disc(x, y, r, c);
}

void note_glyph(Painter& p, float x, float y, float s, uint32_t c, int opa) {
    p.disc(x, y, s * 0.32f, c, opa);
    p.line(x + s * 0.28f, y, x + s * 0.28f, y - s, s * 0.12f, c, opa);
    p.line(x + s * 0.28f, y - s, x + s * 0.7f, y - s * 0.7f, s * 0.12f, c, opa);
}

void icon(Painter& p, Item it, float x, float y) {
    switch (it) {
        case Item::Heart:
            p.disc(x - 9, y - 4, 10, BLUSH_C), p.disc(x + 9, y - 4, 10, BLUSH_C);
            p.tri(x - 18, y, x + 18, y, x, y + 20, BLUSH_C);
            break;
        case Item::Call: p.mic(x, y, 34, ICON_C); break;
        case Item::Knock:
            p.ring(x + 6, y - 4, 14, 3, ICON_C);
            p.disc(x - 8, y + 6, 9, ICON_C);
            break;
        case Item::Peek: p.bot(x, y, 34, ICON_C); break;
        case Item::Hum: note_glyph(p, x - 4, y + 10, 30, ICON_C, 255); break;
    }
}

void draw_cb(lv_event_t* e) {
    if (s_act == Act::None) return;
    Painter p{lv_event_get_layer(e)};
    const float t = s_t;
    const ui::Spot sp = ui::avatar_spot();
    const float r = sp.r;
    switch (s_act) {
        case Act::Knock: {
            for (float k : KNOCKS)  // rings on the glass where it knocked
                if (t >= k && t < k + RING_S) {
                    const float a = (t - k) / RING_S;
                    p.ring(sp.x + r * 0.7f, sp.y + r * 0.6f, 10 + 40 * a, 3, WHITE, (int)(190 * (1 - a)));
                }
            if (t < 3.6f) {  // its fist on the glass, pressing as it knocks
                float push = 0;
                for (float k : KNOCKS)
                    if (t >= k && t < k + 0.16f) push = std::max(push, std::sin(PI * (t - k) / 0.16f));
                hand(p, sp.x + r * 0.55f, sp.y + r * 0.45f, r * (0.17f + 0.07f * push), sp.color);
            } else if (t < 6.4f) {  // a wave
                hand(p, sp.x + r * (0.95f + 0.12f * std::sin(t * 9)), sp.y - r * 0.2f, r * 0.17f, sp.color);
            }
            break;
        }
        case Act::Hum: {
            for (int i = 0; i < s_nnotes; i++) {
                const Note& n = s_notes[i];
                if (t >= n.at && t < n.at + n.d) {  // its mouth, open as the note swells
                    const float o = std::sin(PI * (t - n.at) / n.d);
                    p.disc(sp.x, sp.y + r * 0.56f, r * (0.05f + 0.07f * o), 0x1A1726, 230);
                }
                const float a = (t - n.at) / 1.6f;  // every other note floats up, at either side
                if (i % 2 == 0 && a >= 0 && a < 1)
                    note_glyph(p, sp.x + (i % 4 ? 1 : -1) * r * (0.9f + 0.2f * a), sp.y - r * (0.5f + 0.6f * a), 26,
                               NOTE_C, (int)(230 * (1 - a)));
            }
            break;
        }
        case Act::Shy: {
            const int o = (int)(120 * env(t, SHY_S, 0.15f, 0.6f));
            p.disc(sp.x - r * 0.38f, sp.y + r * 0.18f, r * 0.13f, BLUSH_C, o);
            p.disc(sp.x + r * 0.38f, sp.y + r * 0.18f, r * 0.13f, BLUSH_C, o);
            break;
        }
        case Act::Peek: {
            const float k = ease(seg(t, 0, 0.7f)) * (1 - ease(seg(t, 5.3f, 6.2f)));
            const float x = s_dir > 0 ? W + PEEK_FACE * 0.5f - k * PEEK_FACE * 0.62f : -PEEK_FACE * 0.5f + k * PEEK_FACE * 0.62f;
            ui::draw_face(lv_event_get_layer(e), s_peer, x, sp.y + 4 * std::sin(t * 2), PEEK_FACE, LV_OPA_COVER);
            break;
        }
        case Act::Dream: {
            for (float z0 = std::max(0.0f, std::floor((t - Z_S) / Z_EVERY) * Z_EVERY); z0 <= t; z0 += Z_EVERY) {
                const float a = (t - z0) / Z_S;  // z's rising from its head
                if (a < 0 || a >= 1) continue;
                p.text(sp.x - r * 0.6f - 34 * a, sp.y - r * 0.7f - 62 * a, "z", NOTE_C, &font_ui_24, (int)(220 * (1 - a)));
            }
            if (s_diary.empty()) break;
            const int n = (int)s_diary.size(), i = (int)(t / DREAM_ITEM_S) % n;
            const float ph = std::fmod(t, DREAM_ITEM_S);
            const float k = std::min(1.0f, std::min(ph / 0.4f, (DREAM_ITEM_S - ph) / 0.4f));
            static const float PUFFS[][3] = {{296, 182, 5}, {312, 162, 8}, {338, 116, 26}, {364, 104, 30}, {392, 122, 22},
                                             {362, 134, 26}};
            for (const auto& c : PUFFS) p.disc(c[0], c[1], c[2], BUBBLE_C, (int)(255 * k));
            p.alpha = k;
            icon(p, s_diary[i], 364, 118);
            p.alpha = 1;
            break;
        }
        default: break;
    }
}

// What the overlay may draw on, for this frame: round the face, wide enough for its hand, rings and notes; the edge
// for the bot next door; the bubble for a dream.
lv_area_t area() {
    const ui::Spot sp = ui::avatar_spot();
    const float m = sp.r * 1.6f + 40;
    lv_area_t a{(int32_t)(sp.x - m), (int32_t)(sp.y - m), (int32_t)(sp.x + m), (int32_t)(sp.y + m)};
    if (s_act == Act::Peek) {
        const int32_t w = (int32_t)(PEEK_FACE * 0.75f);
        a = s_dir > 0 ? lv_area_t{W - w, (int32_t)sp.y - 110, W - 1, (int32_t)sp.y + 110}
                      : lv_area_t{0, (int32_t)sp.y - 110, w, (int32_t)sp.y + 110};
    }
    if (s_act == Act::Dream) a.x1 = std::min(a.x1, (int32_t)(sp.x - sp.r * 0.6f - 60)), a.x2 = std::max(a.x2, (int32_t)430), a.y1 = std::min(a.y1, (int32_t)60);
    a.x1 = std::max<int32_t>(a.x1, 0), a.y1 = std::max<int32_t>(a.y1, 0);
    a.x2 = std::min<int32_t>(a.x2, W - 1), a.y2 = std::min<int32_t>(a.y2, H - 1);
    return a;
}

}  // namespace

namespace alive {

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
    const uint32_t now = lv_tick_get();
    if (s_act != Act::None) {
        const float t = secs();
        const bool over = s_act == Act::Dream ? !s_dream : t > length(s_act);
        if (!s_cfg.on || !ui::home_quiet() || over) {
            finish();
        } else {
            s_t = t;
            if (s_act == Act::Knock) {
                for (int k = 0; k < 6; k++)
                    if (t >= KNOCKS[k] && once(k)) sound(ui::AliveSound::Knock);
                if (t >= 6.6f && once(6)) sound(ui::AliveSound::Hmph);
            } else if (s_act == Act::Hum) {
                for (int i = 0; i < s_nnotes; i++)
                    if (t >= s_notes[i].at && once(i)) note(s_notes[i]);
            } else if (s_act == Act::Peek) {
                if (t >= 0.8f && once(0)) sound(ui::AliveSound::Hmph);
            } else if (s_act == Act::Shy) {
                if (once(0)) sound(ui::AliveSound::Oop);
            } else if (s_act == Act::Lit || s_act == Act::Thrilled) {
                if (once(0)) sound(ui::AliveSound::Glad);
            }
            // A dream at half the frame rate: the screen is dim, and nothing in it is quick.
            if (s_act != Act::Dream || (now / 33) % 2 == 0) {
                const lv_area_t a = area();
                redraw(&a);
            }
        }
    }
    if ((int32_t)(now - s_decide_at) >= 0) {
        s_decide_at = now + 1000;
        decide(now);
    }
}

Fx fx() {
    if (s_act == Act::None) return {};
    return motion(secs());
}

bool moving() { return s_act != Act::None; }

void pressed() {
    const uint32_t now = lv_tick_get();
    s_touch = s_company = now;
    if (!s_hearted || now - s_heart_at > 10 * MIN_MS) {  // you were here: a heart in its dreams, once in a while
        s_hearted = true;
        s_heart_at = now;
        remember(Item::Heart);
    }
    if (s_act == Act::Knock) start(Act::Lit), s_swallow_until = now + 1500;  // it lights up
    else if (s_act == Act::Hum) start(Act::Shy), s_swallow_until = now + 1500;  // caught humming
}

bool tapped() {
    const bool took = (int32_t)(s_swallow_until - lv_tick_get()) > 0;
    s_swallow_until = 0;
    return took;
}

void settled(int page) {
    if (page == s_thrill_page && (int32_t)(s_thrill_until - lv_tick_get()) > 0 && s_act == Act::None && s_cfg.on) {
        s_thrill_page = -1;
        start(Act::Thrilled);
    }
}

void woke(bool touch) {
    if (!touch) {  // alive turned the screen on to knock: decide() starts it
        if (s_act == Act::Dream) finish();
        return;
    }
    s_touch = s_company = lv_tick_get();
    if (s_act == Act::Dream) {
        finish();
        if (s_cfg.on) start(Act::Stretch);
    } else if (s_act == Act::Hum) {
        start(Act::Shy);
    }
}

void dimmed() {
    if (s_act != Act::None && s_act != Act::Hum && s_act != Act::Dream) finish();
}

}  // namespace alive

namespace ui {

void set_alive(const Alive& a) {
    if (a == s_cfg) return;
    s_cfg = a;
    if (s_peeked.size() != a.unseen.size()) s_peeked.assign(a.unseen.size(), 0);
    if (!a.on && s_act != Act::None) finish();
}

void alive_call() {
    s_company = lv_tick_get();
    remember(Item::Call);
}

void alive_sleep(bool dream) {
    if (dream && s_cfg.on && home_quiet() && s_act == Act::None) {
        if (s_diary.empty()) remember(Item::Heart);  // a quiet day: it dreams of you anyway
        s_dream = true;
        start(Act::Dream);
    } else if (!dream && s_dream) {
        s_dream = false;
    }
}

bool alive_dreaming() { return s_dream; }

bool alive_play(const std::string& what) {
    if (!home_quiet()) return false;
    if (s_act != Act::None) finish();
    const bool dim = screen_dimmed();
    if (what == "knock" && !dim) return start(Act::Knock), true;
    if (what == "hum") return start(Act::Hum), true;
    if (what == "peek" && !dim && page_count() >= 2) {
        s_dir = 1;
        s_peer = (page() + 1) % page_count();
        start(Act::Peek);
        return true;
    }
    if (what == "dream" && dim) {
        if (s_diary.empty()) remember(Item::Heart), remember(Item::Call), remember(Item::Hum);
        s_dream = true;
        start(Act::Dream);
        return true;
    }
    return false;
}

}  // namespace ui
