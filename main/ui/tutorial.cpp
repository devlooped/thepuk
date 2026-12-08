// The first bot and its lessons (ui.h start_tutorial), and the tutorial's card again from the settings.
// The first bot after the sign-in: it lands, the others at the edges (Jarvis and a provider's own screen: their hint
// line says hello), then the lessons. Each waits for its gesture on the real screen, which does the tutorial's thing,
// not the app's: a tap starts no conversation (rings spread from the face), a swipe sideways turns the bot page (which
// stays), the swipe down brings the quick panel down with the finger and lets it go back, the hold opens the settings.
// The last lesson is over them (over_settings): the side button, Back/Sleep, leaves them (and in a conversation,
// mutes; held, hangs up); it is done when they are left. A done lesson's dot turns mint and the next one starts;
// 8 s without the gesture, a ghost hand shows it (none for the button) and the lesson goes on waiting. Skip, whose touch area
// reaches the lower edge and where no gesture counts, or the button's short press ends them; the end says where the
// card is.
// A lesson's caption is the mode's own status line (ui.cpp show_status). The object is over the home screens and the
// status, under the quick panel, and takes every touch while it shows.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

enum class Stage { Off, Arrival, Lesson, Done, Card };
enum class Lesson { Tap, Swipe, Down, Hold, Back };

constexpr uint32_t MOMENT_MS = 3000;       // each moment: the lab's 38 frames at 15 fps, and a breath
constexpr uint32_t MOMENT_ANIM_MS = 2533;
constexpr uint32_t DONE_MS = 4000;         // the end, unless a tap closes it first
constexpr uint32_t DONE_ANIM_MS = 1600;
constexpr uint32_t GHOST_AFTER_MS = 8000;  // a lesson without its gesture this long: the ghost hand
constexpr uint32_t GHOST_MS = 2667, GHOST_HOLD_MS = 2933;
constexpr uint32_t BEAT_MS = 1333;         // a lesson's breathing
constexpr uint32_t FRAME_MS = 66;          // the animations at 15 fps, as the lab's
constexpr uint32_t RIPPLE_MS = 907, RIPPLE_GAP_MS = 373;  // a tap's two rings
constexpr int SLOP = 12;
constexpr float PULL_LEARNT = 0.15f;       // the panel this far down: the swipe down counts
constexpr int SKIP_TOP = H - 92, SKIP_HALF = 100;  // Skip's touch area: to the lower edge, 92 px high
constexpr uint32_t SKIP_FILL = 0x26262B;
constexpr float PLAIN_R = 110;             // a provider's screen without a disc: what the tap's rings go round
constexpr float CORE_R = 66;               // the HUD's core (ui.cpp HUD_CORE_R)

lv_obj_t* s_obj = nullptr;
Stage s_stage = Stage::Off;
uint32_t s_at = 0, s_frame_at = 0;
std::string s_say;   // the hello off the bot pages: the arrival's caption
Lesson s_list[5];
int s_n = 0, s_i = 0;
uint32_t s_wait_from = 0;  // the lesson has waited since then (its start, the last touch, the last ghost)
uint32_t s_done_at = 0;    // its gesture came (0: not yet)
uint32_t s_ghost_at = 0;   // the ghost hand shows it (0: not)
bool s_opened = false;     // the hold lesson opened the settings
bool s_replay = false;     // played again from the settings: the end gives way to the card
uint32_t s_paused_at = 0;  // a notice came over it then: its clocks wait (0: none)

// The finger.
bool s_down = false, s_in_skip = false, s_pulling = false;
bool s_no_pull = false;  // this press moved as no swipe down does: it won't be one
lv_point_t s_from{}, s_pt{};
int s_moved = 0;
uint32_t s_down_at = 0;
float s_pulled = 0;

// The bot pages, the Jarvis HUD, a provider's screen drawn round a disc, or one without (plain: as the bot pages, but
// with no face to ring nor bots to swipe between).
enum class Look { Pages, Hud, Disc, Plain };
Look look() {
    if (ui::scene() == ui::Scene::Bots) return Look::Pages;
    if (ui::scene() == ui::Scene::Jarvis) return Look::Hud;
    return ui::disc_scene() ? Look::Disc : Look::Plain;
}
bool bot_pages() { return look() == Look::Pages; }
bool hud() { return look() == Look::Hud; }
bool disc() { return look() == Look::Disc; }
float ring_r() { return disc() ? (float)ui::disc_scene()->disc_r : PLAIN_R; }  // off the pages and the HUD
uint32_t ink() { return disc() ? ui::disc_scene()->ink : WHITE; }
float face_y() { return bot_pages() ? ui::face_y() : CY; }
Lesson lesson() { return s_list[std::clamp(s_i, 0, std::max(0, s_n - 1))]; }
float since(uint32_t t) { return (float)lv_tick_elaps(t); }
int fade(float t, float in0, float in1, float out0, float out1) {
    return (int)(255 * seg(t, in0, in1) * (1 - seg(t, out0, out1)));
}
// The tutorial's own colour (its arrows, the hold's ring), light for marks on black and deep for the ring over a face:
// violet, unless what it is drawn over is near violet itself (a violet or blue bot, a disc of that ink), then yellow;
// white for one that is near both. A grey or white bot keeps the violet.
struct Accent {
    uint32_t light, deep;
};
constexpr Accent ACC_VIOLET{LILAC, VIOLET}, ACC_YELLOW{0xFFD84A, AMBER}, ACC_WHITE{WHITE, G1};
constexpr float NEAR_HUE = 55;  // degrees: closer than this and the two read as one colour

// A colour's hue in degrees (0..360), and how saturated it is (0 grey .. 1).
float hue_of(uint32_t c, float* sat) {
    const float r = ((c >> 16) & 0xFF) / 255.0f, g = ((c >> 8) & 0xFF) / 255.0f, b = (c & 0xFF) / 255.0f;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    *sat = mx > 0 ? d / mx : 0;
    if (d <= 0) return 0;
    float h = mx == r ? std::fmod((g - b) / d, 6.0f) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    h *= 60;
    return h < 0 ? h + 360 : h;
}
float hue_gap(float a, float b) {
    const float d = std::fabs(a - b);
    return std::min(d, 360 - d);
}
// Whether the tutorial's colour c would melt into the colour under it.
bool melts_into(uint32_t c, uint32_t under) {
    float s1, s2;
    const float h1 = hue_of(c, &s1), h2 = hue_of(under, &s2);
    return s2 >= 0.25f && hue_gap(h1, h2) < NEAR_HUE;
}
Accent accent() {
    uint32_t under;
    if (bot_pages()) under = ui::page_color();
    else if (disc()) under = ink();
    else return ACC_VIOLET;  // the HUD's cyan and a plain screen's white leave the violet clear
    if (!melts_into(ACC_VIOLET.deep, under)) return ACC_VIOLET;
    if (!melts_into(ACC_YELLOW.deep, under)) return ACC_YELLOW;
    return ACC_WHITE;
}

// What the button does in a conversation: the last lesson and the card say it in the same words.
constexpr const char* IN_A_CALL = "In a call: press to mute,\nhold to end";

float beat() { return 0.5f - 0.5f * std::cos((float)(lv_tick_get() % BEAT_MS) / BEAT_MS * 2 * PI); }
float loop() { return (float)(lv_tick_get() % BEAT_MS) / BEAT_MS; }
uint32_t ghost_ms() { return lesson() == Lesson::Hold ? GHOST_HOLD_MS : GHOST_MS; }

const char* caption_of(Lesson l) {
    switch (l) {
        case Lesson::Tap: return bot_pages() ? "Tap me to talk" : "Tap to talk";
        case Lesson::Swipe: return "Now swipe sideways";
        case Lesson::Down: return ui::tab_home() ? "Swipe down from the top" : "Swipe down";
        case Lesson::Hold: return hud() ? "Hold" : "Press and hold";  // the HUD's words on one line, clear of the dots
        default: return hud() ? "Back" : "Press Back/Sleep";
    }
}

// The swipe down's handle: the pull tab (the bot pages, a plain screen) and the HUD's marker at 12 o'clock are the
// mode's own, and the arrow comes out under them; round a disc the lesson draws one.
bool own_handle() { return !disc(); }
float arrow_y() { return ui::tab_home() ? 80 : hud() ? 52 : 40; }

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}
void redraw(float x0, float y0, float x1, float y1) {
    const lv_area_t a = {(int32_t)x0, (int32_t)y0, (int32_t)x1, (int32_t)y1};
    lv_obj_invalidate_area(s_obj, &a);
}

// ---- drawing ------------------------------------------------------------------------------------------------------

// The first bot lands with a small bounce, the others wait at the edges: which is already the swipe (tutorial-0-bot).
void meet(Painter& p, float t) {
    p.fill(BLACK);
    const int page = ui::page(), n = ui::page_count();
    const float fy = ui::face_y(), in = seg(t, 0.05f, 0.40f);
    const float s = in < 1 ? ease(in) * (1 + 0.12f * std::sin(in * PI)) : 1;
    ui::draw_face(p.L, page, CX, fy, 208 * s, LV_OPA_COVER);
    const int lh = text_line_h();
    const std::string say = fit(p, s_say, 2.0f * chord(302 + lh / 2.0f, 16));
    p.text(CX, 302, say.c_str(), G1, text_font(), (int)(255 * seg(t, 0.40f, 0.55f)));
    if (n < 2) return;
    const int o2 = (int)(255 * seg(t, 0.60f, 0.75f));
    if (page + 1 < n) ui::draw_face(p.L, page + 1, W + 58, fy, 150, (lv_opa_t)o2);
    if (page > 0 || n >= 3) ui::draw_face(p.L, page > 0 ? page - 1 : n - 1, -58, fy, 150, (lv_opa_t)o2);
    char more[24];
    std::snprintf(more, sizeof(more), "and %d more", n - 1);
    p.text(CX, 302 + lh + 14, more, G2, text_font(), o2);
}

// Which lesson, the ones done in mint, and the way out: a button whose touch area reaches the lower edge. Jarvis in
// the HUD's lettering and colours; on a provider's own screen lower and smaller, under its hint line (the lesson's
// caption). Placed below the wrapped caption so a two-line caption at Larger never collides with the dots.
void steps(Painter& p) {
    const int done = s_done_at ? s_i : s_i - 1;
    const bool own = !bot_pages() && !hud();
    const int lh = text_line_h();
    const char* cap = caption_of(lesson());
    float y = 354;
    if (own) {
        const float hy = ui::custom_scene()->hint_y;
        const float bot = hy - lh / 2.0f + wrapped_h(cap, 380);
        y = std::max(hy + 43.0f, bot + 12.0f);
    } else if (bot_pages()) {
        const float bot = 310.0f - lh / 2.0f + wrapped_h(cap, 380);
        y = std::max(354.0f, bot + 12.0f);
    }
    for (int i = 0; i < s_n; i++) {
        const bool cur = i == s_i, d = i <= done;
        const uint32_t off = hud() ? HUD_CYAN : G4;
        p.disc(CX + (i - (s_n - 1) / 2.0f) * 22, y, cur ? 6 : 4, d ? MINT : cur ? WHITE : off, d || cur || !hud() ? 255 : 110);
    }
    if (hud()) {
        p.rect(CX - 62, 382, 124, 46, 23, HUD_SHEET);
        p.frame(CX - 62, 382, 124, 46, 23, 2, HUD_CYAN, 160);
        p.text(CX, 405, "SKIP", HUD_CYAN, &font_hud_24, 255, 0, 2);
    } else if (own) {
        const float sh = std::min(42.0f, std::max(32.0f, (float)lh + 6.0f));
        const float sw = std::max(112.0f, p.text_w("Skip") + 48.0f);
        const float st = std::min(y + 10.0f, H - sh - 16.0f);
        p.rect(CX - sw / 2, st, sw, sh, sh / 2, SKIP_FILL);
        p.text(CX, st + sh / 2, "Skip", WHITE);
    } else {
        const float sh = std::max(46.0f, (float)lh + 8.0f);
        const float sw = std::max(124.0f, p.text_w("Skip") + 52.0f);
        const float st = std::min(std::max(382.0f, y + 12.0f), H - sh - 20.0f);
        p.rect(CX - sw / 2, st, sw, sh, sh / 2, SKIP_FILL);
        p.text(CX, st + sh / 2, "Skip", WHITE);
    }
}

// One ring spreading from the face, k 0..1 of the way (a tap's answer).
void ripple(Painter& p, float k) {
    if (k <= 0 || k >= 1) return;
    const int o = (int)(220 * (1 - k));
    if (hud()) p.ring(CX, CY, lerp(70, 140, k), 4, HUD_CYAN, o);
    else if (bot_pages()) p.ring(CX, face_y(), lerp(108, 168, k), 4, ui::page_color(), o);
    else p.ring(CX, CY, lerp(ring_r() + 4, ring_r() + 60, k), 4, ink(), o);
}

// Where the ghost finger taps and holds: a little right of and below the face's middle.
lv_point_t finger_at() {
    if (hud()) return {CX + 14, CY + 22};
    return {CX + 20, (int32_t)face_y() + 30};
}

// What a lesson shows while it waits for you.
void you_try(Painter& p, Lesson l) {
    const float b = beat(), fy = face_y();
    switch (l) {
        case Lesson::Tap: {  // a ring breathing round the face
            const int o = (int)lerp(90, 255, b);
            if (hud()) p.ring(CX, CY, CORE_R + 12 + 8 * b, 4, HUD_CYAN, o);
            else if (bot_pages()) p.ring(CX, fy, 114 + 10 * b, 4, ui::page_color(), o);
            else p.ring(CX, CY, ring_r() + 8 + 8 * b, 4, ink(), o);
            break;
        }
        case Lesson::Swipe:
            for (int k = 0; k < 2; k++) {
                const int o = (int)lerp(130, 255, k == 0 ? b : 1 - b * 0.5f);
                p.chevron(40 + k * 22 - 10 * b, fy, 52, Dir::Left, 6, accent().light, o);
                p.chevron(W - 40 - k * 22 + 10 * b, fy, 52, Dir::Right, 6, accent().light, o);
            }
            break;
        case Lesson::Down:
            if (!own_handle()) p.rect(CX - 24, 14, 48, 6, 3, accent().light);
            p.chevron(CX, arrow_y() + 10 * b, 52, Dir::Down, 6, accent().light, (int)lerp(150, 255, b));
            break;
        case Lesson::Hold:  // where the finger goes and stays: a pad, and a ring sweeping round it as a hold takes
            p.disc(CX, fy, 34, WHITE, 70);
            p.ring(CX, fy, 48, 6, SKIP_FILL);
            p.arc(CX, fy, 48, 6, 270, 270 + 360 * seg(loop(), 0.1f, 0.8f), accent().light);
            break;
        case Lesson::Back: break;  // over the settings, which the hold opened (over_settings)
    }
}

// The quick panel's dial is drawn round the home screen's middle, not over it: the lesson's marks (the steps, Skip,
// the arrow) give way as it opens. 1 while it is closed.
float under_dial() { return 1 - seg(shade::disc(), 0, 0.3f); }

// The ghost hand's pull: down 300 px and let go, the panel finishing by itself; then it goes back up, so the lesson
// ends where it began.
float ghost_pull(float t, float* finger_y, float* finger_opa) {
    const float u = std::min(1.0f, t / 0.62f), drag = ease(seg(u, 0.12f, 0.55f));
    *finger_y = lerp(26, 300, drag);
    *finger_opa = seg(u, 0.0f, 0.08f) * (1 - seg(u, 0.56f, 0.64f));
    const float open = lerp((*finger_y - 26) / H, 1.0f, ease(seg(u, 0.56f, 0.76f)));
    return open * (1 - ease(seg(t, 0.80f, 0.94f)));
}

// The pages under the ghost's swipe: as far as its finger has gone, then back.
float ghost_nudge(float t) { return lerp(0, 230, ease(seg(t, 0.22f, 0.62f))) * (1 - ease(seg(t, 0.70f, 0.90f))); }

// The ghost hand: the gesture shown, the puck playing along.
void ghost(Painter& p, Lesson l, float t) {
    const lv_point_t f = finger_at();
    switch (l) {
        case Lesson::Tap: {
            steps(p);
            for (float start : {0.30f, 0.44f}) ripple(p, seg(t, start, start + 0.34f));
            const float press = ease(seg(t, 0.22f, 0.30f)) * (1 - ease(seg(t, 0.42f, 0.50f)));
            p.finger(f.x, f.y, press, fade(t, 0.05f, 0.15f, 0.62f, 0.72f));
            break;
        }
        case Lesson::Swipe:
            steps(p);
            p.finger(lerp(350, 120, ease(seg(t, 0.22f, 0.62f))), face_y() + 40, 1, fade(t, 0.08f, 0.18f, 0.64f, 0.74f));
            break;
        case Lesson::Down: {
            p.alpha = under_dial();
            steps(p);
            p.alpha = 1;
            float fy, fo;
            const float open = ghost_pull(t, &fy, &fo);
            if (!own_handle()) p.rect(CX - 24, 18, 48, 6, 3, G2, (int)(255 * (1 - seg(open, 0, 0.05f))));
            if (fo > 0 && t < 0.62f) p.finger(CX, fy, 1, (int)(255 * fo));
            break;
        }
        case Lesson::Hold: {
            const float held = seg(t, 0.20f, 0.52f), open = ease(seg(t, 0.52f, 0.64f));
            if (open < 1) {
                p.alpha = 1 - open;
                steps(p);
                p.alpha = 1;
            }
            p.fill(BLACK, (int)(229 * open));  // as the settings' drum
            // The caption goes: the settings say it now.
            const int lh = text_line_h();
            const int ch = wrapped_h(caption_of(Lesson::Hold), 380) + 12;
            if (hud()) p.rect(80, 300, W - 160, 70, 0, BLACK, (int)(255 * open));
            else if (bot_pages()) p.rect(40, 310 - lh / 2.0f - 6, W - 80, (float)ch, 0, BLACK, (int)(255 * open));
            else p.rect(60, ui::custom_scene()->hint_y - lh / 2.0f - 6, W - 120, (float)ch, 0, BLACK, (int)(255 * open));
            if (held > 0 && open < 1) p.arc(f.x, f.y, 44, 5, 270, 270 + 360 * held, accent().deep, (int)(255 * (1 - open)));
            if (open > 0) {  // the settings, as the quick panel's Settings button names them
                p.alpha = open;
                p.gear(CX, CY - 24, 40, WHITE);
                p.text(CX, CY + 48, "Settings", WHITE);
                p.alpha = 1;
            }
            p.finger(f.x, f.y, ease(seg(t, 0.12f, 0.20f)), fade(t, 0.04f, 0.12f, 0.80f, 0.90f));
            break;
        }
        case Lesson::Back: break;  // never one: a finger can't show a button
    }
}

void lessons(Painter& p) {
    const Lesson l = lesson();
    if (s_ghost_at) return ghost(p, l, since(s_ghost_at) / ghost_ms());
    p.alpha = under_dial();
    if (p.alpha <= 0) return;
    steps(p);
    if (!s_done_at) you_try(p, l);
    else if (l == Lesson::Tap)
        for (int k = 0; k < 2; k++) ripple(p, (since(s_done_at) - k * RIPPLE_GAP_MS) / RIPPLE_MS);
    // A finger holding: a ring fills round it for as long as a hold takes, full as the hold opens the settings.
    if (l == Lesson::Hold && s_down && !s_done_at && !s_in_skip && s_moved < SLOP)
        p.arc(s_pt.x, s_pt.y, 44, 5, 270, 270 + 360 * seg(since(s_down_at), 0, ui::HOLD_MS), accent().deep);
}

// The end: marked as seen, and where to find it again.
void finished(Painter& p, float t) {
    p.fill(BLACK);
    const float c = ease(seg(t, 0.05f, 0.35f));
    p.ring(CX, 162, 62 * c, 5, MINT);
    p.check(CX, 162, 54 * c, 7, MINT);
    const int o = (int)(255 * seg(t, 0.35f, 0.55f));
    const int lh = text_line_h(), big_h = text_line_h(&font_rsvp_38);
    const float head_y = 266;
    p.text(CX, head_y, "You're set", WHITE, &font_rsvp_38, o);
    p.text(CX, head_y + big_h / 2.0f + 12 + lh, "Again any time:\nSettings \xE2\x86\x92 Tutorial", G1, text_font(), o);
}

// Height of the five lines inside card_lines() plus its scrim margins.
float card_scrim_h() { return 5 * text_line_h() + 26.0f; }

// The card's lines on a dark scrim of their own, so the screen under them (a face, the HUD's lettering) doesn't run
// through the words: what a tap and a hold do, then the button by its name and what it does in a call.
void card_lines(Painter& p, float scrim_top) {
    const int lh = text_line_h();
    const float h = card_scrim_h();
    const float w = std::min(396.0f, std::max(356.0f, (float)p.text_w("In a call: press to mute,") + 32.0f));
    p.rect(CX - w / 2, scrim_top, w, h, 28, BLACK, 225);
    const float y0 = scrim_top + 10 + lh / 2.0f;
    p.text(CX, y0, "Tap: talk", WHITE);
    p.text(CX, y0 + lh, "Hold: settings", WHITE);
    p.text(CX, y0 + 2 * lh + 4, "Back/Sleep", WHITE);
    p.text(CX, y0 + 3.5f * lh + 6, IN_A_CALL, G1);
}

// All the gestures on one card over the dimmed home screen.
void card(Painter& p) {
    const int lh = text_line_h();
    const bool bots = bot_pages();
    const bool rd = !bots && disc();  // round a disc: tighter at the top
    p.fill(BLACK, bots ? 150 : rd ? 175 : 190);
    p.rect(CX - 24, rd ? 10 : 12, 48, 6, 3, accent().light);
    p.chevron(CX, rd ? 28 : 30, 26, Dir::Down, 5, accent().light);
    // "Swipe down: quick panel" stays on one line when it fits inside the circle at the top, else wraps onto two.
    const char* down_one = "Swipe down: quick panel";
    const float one_y = rd ? 60.0f : 68.0f;
    float top_end;
    if (p.text_w(down_one) <= 2.0f * chord(one_y - lh / 2.0f, 16)) {
        p.text(CX, one_y, down_one, WHITE);
        top_end = one_y + lh / 2.0f;
    } else {
        const float top_y = 46.0f;
        p.text(CX, top_y + lh, "Swipe down:\nquick panel", WHITE);
        top_end = top_y + 2 * lh;
    }
    const float close_y = lh <= 30 ? 430.0f : 424.0f;
    const float close_top = close_y - lh / 2.0f;
    const float scrim_h = card_scrim_h();
    float scrim_top;
    if (ui::page_count() >= 2) {
        scrim_top = close_top - 6 - scrim_h;
        const float bots_y = (top_end + scrim_top) / 2.0f;
        const float edge_x = chord(bots_y, 26);
        p.chevron(CX - edge_x, bots_y, 30, Dir::Left, 5, accent().light);
        p.chevron(CX + edge_x, bots_y, 30, Dir::Right, 5, accent().light);
        p.text(CX + edge_x - 22, bots_y, "Bots", WHITE, text_font(), 255, 1);
    } else {
        scrim_top = (top_end + close_top - scrim_h) / 2.0f;
    }
    card_lines(p, scrim_top);
    p.text(CX, close_y, "Tap to close", G1);
}

void draw_cb(lv_event_t* e) {
    Painter p{lv_event_get_layer(e)};
    const float t = since(s_at);
    switch (s_stage) {
        case Stage::Arrival:
            if (bot_pages()) meet(p, std::min(1.0f, t / MOMENT_ANIM_MS));
            break;
        case Stage::Lesson: lessons(p); break;
        case Stage::Done: finished(p, std::min(1.0f, t / DONE_ANIM_MS)); break;
        case Stage::Card: card(p); break;
        case Stage::Off: break;
    }
}

// ---- the stages ---------------------------------------------------------------------------------------------------

void cover_cb(lv_event_t* e) {
    if (tutorial::covers()) ui::set_covered(e);  // a moment's or the end's black over all of it
}

void show(Stage st) {
    const bool was = s_stage != Stage::Off;
    s_stage = st;
    s_at = lv_tick_get();
    s_frame_at = s_paused_at = 0;
    s_down = s_pulling = false;
    if (st == Stage::Off) lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    redraw();
    ui::caption_changed();
    if ((st != Stage::Off) != was) ui::panel_changed();
}

void seen() {
    if (ui::callbacks().on_tutorial) ui::callbacks().on_tutorial();
}

// The ghost's doings undone: the pages back where they settled, the panel back up.
void stop_ghost() {
    if (!s_ghost_at) return;
    s_ghost_at = 0;
    s_wait_from = lv_tick_get();
    if (lesson() == Lesson::Swipe) ui::nudge_pages(0);
    if (lesson() == Lesson::Down) shade::demo(0);
    redraw();
}

// Out of the lessons, leaving nothing of theirs behind.
void leave_lessons() {
    stop_ghost();
    if (s_pulling) {
        status::tab_pull(0);
        shade::close(true);
    }
    if (s_opened) ui::close_settings();
    s_opened = false;
}

void begin(int i) {
    s_i = i;
    s_done_at = s_ghost_at = 0;
    s_wait_from = lv_tick_get();
    redraw();
    if (lesson() == Lesson::Back) wizard::refresh();  // its words go over the settings
    ui::caption_changed();
}

void finish() {
    leave_lessons();
    seen();
    show(Stage::Done);
}

// The end over: the home screen, or after a replay the card of all the gestures.
void after_done() {
    const bool replay = s_replay;
    s_replay = false;
    show(replay ? Stage::Card : Stage::Off);
}

void learnt() {
    s_done_at = lv_tick_get();
    stop_ghost();
    redraw();
}

void lesson_tick(bool frame) {
    const Lesson l = lesson();
    if (s_done_at) {
        const uint32_t d = lv_tick_elaps(s_done_at);
        if (l == Lesson::Tap && frame && d < RIPPLE_MS + RIPPLE_GAP_MS + FRAME_MS) redraw(CX - 180, 0, CX + 180, 410);
        // The hold's settings stay open into the next lesson (Back), which waits for them to be left.
        const uint32_t next = l == Lesson::Tap ? RIPPLE_MS + RIPPLE_GAP_MS : l == Lesson::Hold ? 300 : 600;
        if (d >= next && !s_down && !shade::shown() && (l == Lesson::Hold || !ui::settings_shown())) {
            if (s_i + 1 < s_n) begin(s_i + 1);
            else finish();
        }
        return;
    }
    if (s_ghost_at) {
        const float t = since(s_ghost_at) / ghost_ms();
        if (t >= 1) return stop_ghost();
        if (l == Lesson::Swipe) ui::nudge_pages(ghost_nudge(t));
        if (l == Lesson::Down) {
            float fy, fo;
            if (!shade::demo(ghost_pull(t, &fy, &fo))) return stop_ghost();  // a finger of its own on the panel
        }
        if (frame) redraw();
        return;
    }
    if (l == Lesson::Back) {  // no ghost for a button: done once the settings are left, by it or any other way
        if (!ui::settings_shown()) {
            s_opened = false;
            learnt();
        }
        return;
    }
    if (!s_down && lv_tick_elaps(s_wait_from) >= GHOST_AFTER_MS) {
        s_ghost_at = lv_tick_get();
        redraw();
        return;
    }
    if (!frame) return;
    const float fy = face_y();
    switch (l) {  // what breathes, alone
        case Lesson::Tap: redraw(CX - 150, fy - 150, CX + 150, fy + 150); break;
        case Lesson::Swipe:
            redraw(0, fy - 40, 110, fy + 40);
            redraw(W - 110, fy - 40, W, fy + 40);
            break;
        case Lesson::Down: redraw(CX - 40, 8, CX + 40, 112); break;
        case Lesson::Hold:
            redraw(CX - 60, fy - 60, CX + 60, fy + 60);
            if (s_down) redraw(s_pt.x - 52, s_pt.y - 52, s_pt.x + 52, s_pt.y + 52);
            break;
        case Lesson::Back: break;
    }
}

bool in_skip(lv_point_t p) { return p.y >= SKIP_TOP && std::abs(p.x - CX) <= SKIP_HALF; }

void touch_cb(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt{};
    lv_indev_get_point(lv_indev_active(), &pt);
    switch (s_stage) {
        case Stage::Done:
            if (code == LV_EVENT_RELEASED) after_done();
            return;
        case Stage::Card:
            if (code == LV_EVENT_RELEASED) show(Stage::Off);
            return;
        case Stage::Lesson: break;
        default: return;  // a moment: to watch
    }
    const Lesson l = lesson();
    if (code == LV_EVENT_PRESSED) {
        stop_ghost();
        s_down = true;
        s_from = s_pt = pt;
        s_moved = 0;
        s_down_at = s_wait_from = lv_tick_get();
        s_in_skip = in_skip(pt);
        s_pulling = s_no_pull = false;
        s_pulled = 0;
        return;
    }
    if (!s_down) return;
    const int dx = pt.x - s_from.x, dy = pt.y - s_from.y;
    s_moved = std::max(s_moved, std::max(std::abs(dx), std::abs(dy)));
    s_pt = pt;
    s_wait_from = lv_tick_get();
    if (code == LV_EVENT_PRESSING) {
        // The swipe down, as from the home screen: the tab stretches, then the panel follows the finger.
        if (l == Lesson::Down && !s_done_at && !s_in_skip && !s_pulling && !s_no_pull) {
            const ui::PullIs j = ui::pull_judge(s_from.y, dx, dy);
            s_pulling = j == ui::PullIs::Yes;
            s_no_pull = j == ui::PullIs::No;
        }
        if (s_pulling) s_pulled = std::max(s_pulled, ui::pull_follow(dy));
        return;
    }
    if (code == LV_EVENT_LONG_PRESSED) {
        if (l == Lesson::Hold && !s_done_at && !s_in_skip && s_moved < SLOP) {
            learnt();
            s_opened = true;
            if (ui::callbacks().on_long_press) ui::callbacks().on_long_press();  // the app's settings
        }
        return;
    }
    // Released, or lost.
    s_down = false;
    if (l == Lesson::Hold) redraw();
    if (s_pulling) {  // it goes back up: the tutorial's swipe down opens nothing
        s_pulling = false;
        status::tab_pull(0);
        shade::close(true);
        if (s_pulled >= PULL_LEARNT && !s_done_at) learnt();
        return;
    }
    if (code != LV_EVENT_RELEASED || s_done_at) return;
    if (s_in_skip) {
        if (in_skip(pt) && s_moved < SLOP) finish();
        return;
    }
    if (l == Lesson::Tap && s_moved < SLOP && lv_tick_elaps(s_down_at) < ui::HOLD_MS) {
        learnt();
    } else if (l == Lesson::Swipe && std::abs(dx) >= ui::SWIPE_PX && std::abs(dx) > std::abs(dy)) {  // as between bots
        const int n = ui::page_count(), way = dx < 0 ? 1 : -1;
        if (n >= 2) ui::go_to((ui::page() + way + n) % n, true);
        learnt();
    }
}

}  // namespace

namespace tutorial {

void init(lv_obj_t* screen) {
    s_obj = lv_obj_create(screen);
    lv_obj_remove_style_all(s_obj);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);  // over the home screen: nothing under it gets a touch
    lv_obj_set_size(s_obj, W, H);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(s_obj, cover_cb, LV_EVENT_COVER_CHECK, nullptr);
    for (lv_event_code_t c :
         {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_LONG_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(s_obj, touch_cb, c, nullptr);
}

void tick() {
    if (s_stage == Stage::Off) return;
    // Under a notice (the setup QR, a sign-in, an update) nothing moves or is drawn: its clocks wait for it to go, and
    // the ghost hand puts back what it moved.
    if (ui::notice_visible()) {
        if (!s_paused_at) {
            s_paused_at = lv_tick_get();
            stop_ghost();
        }
        return;
    }
    if (s_paused_at) {
        const uint32_t d = lv_tick_elaps(s_paused_at);
        s_paused_at = 0;
        for (uint32_t* t : {&s_at, &s_wait_from, &s_down_at})
            *t += d;
        if (s_done_at) s_done_at += d;
        redraw();
    }
    const uint32_t t = lv_tick_elaps(s_at);
    const bool frame = lv_tick_elaps(s_frame_at) >= FRAME_MS;
    if (frame) s_frame_at = lv_tick_get();
    switch (s_stage) {
        case Stage::Arrival:
            if (t >= MOMENT_MS) {
                show(Stage::Lesson);
                begin(0);
            } else if (frame && bot_pages() && t < MOMENT_ANIM_MS + FRAME_MS) {
                redraw();
            }
            break;
        case Stage::Done:
            if (t >= DONE_MS) after_done();
            else if (frame && t < DONE_ANIM_MS + FRAME_MS) redraw();
            break;
        case Stage::Lesson: lesson_tick(frame); break;
        default: break;
    }
}

void dimmed() {
    // Nobody is watching: the lessons as if skipped, without the end; under a notice they weren't seen at all.
    if (s_stage == Stage::Arrival || s_stage == Stage::Lesson) {
        leave_lessons();
        if (!ui::notice_visible()) seen();
    }
    if (s_stage != Stage::Off) show(Stage::Off);
}

void end() {
    if (s_stage == Stage::Arrival || s_stage == Stage::Lesson) leave_lessons();
    if (s_stage != Stage::Off) show(Stage::Off);
}

bool shown() { return s_obj && s_stage != Stage::Off; }
bool covers() { return s_stage == Stage::Done || (s_stage == Stage::Arrival && bot_pages()); }

const char* caption() {
    if (s_stage == Stage::Lesson) return caption_of(lesson());
    if (s_stage == Stage::Arrival && !bot_pages()) return s_say.c_str();
    return nullptr;
}

void refresh() {
    if (shown()) redraw();
}

void card() { show(Stage::Card); }

bool skip() {
    switch (s_stage) {
        case Stage::Off: return false;
        case Stage::Arrival:
        case Stage::Lesson: finish(); return true;
        default: show(Stage::Off); return true;
    }
}

// The last lesson, over the settings the hold opened (once their own ghost finger is done): the button, Back/Sleep,
// leaves them; in a conversation a press mutes and a hold hangs up.
void over_settings(Painter& p) {
    if (s_stage != Stage::Lesson || lesson() != Lesson::Back || s_done_at) return;
    const bool h = hud();
    p.fill(BLACK, 215);
    const int lh = text_line_h(), big_h = text_line_h(&font_rsvp_38);
    constexpr float g1 = 6, g2 = 6, g3 = 20;
    const float total = lh + g1 + big_h + g2 + lh + g3 + 2 * lh;
    float y = CY - total / 2.0f;
    p.text(CX, y + lh / 2.0f, "Press", h ? HUD_CYAN : G1);
    y += lh + g1;
    p.text(CX, y + big_h / 2.0f, "Back/Sleep", h ? HUD_ORANGE : WHITE, &font_rsvp_38);
    y += big_h + g2;
    p.text(CX, y + lh / 2.0f, "to close the settings", h ? HUD_CYAN : G1);
    y += lh + g3;
    p.text(CX, y + lh, IN_A_CALL, G2);
}

}  // namespace tutorial

namespace ui {

bool start_tutorial(const std::string& assistant) {
    if (!screen_free()) return false;
    s_n = 0;
    s_list[s_n++] = Lesson::Tap;
    if (page_count() >= 2) s_list[s_n++] = Lesson::Swipe;  // nothing to swipe between otherwise
    s_list[s_n++] = Lesson::Down;
    s_list[s_n++] = Lesson::Hold;
    s_list[s_n++] = Lesson::Back;  // over the settings the hold opened
    s_i = 0;
    s_say = "Say hi to " + assistant;
    s_replay = false;
    show(Stage::Arrival);
    return true;
}

void replay_tutorial(const std::string& assistant) {
    wizard::close();
    if (!assistant.empty() && start_tutorial(assistant)) {
        s_replay = true;
        return;
    }
    if (!tutorial::shown()) tutorial::card();
}

}  // namespace ui
