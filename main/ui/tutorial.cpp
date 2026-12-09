// The first bot and its lessons (ui.h start_tutorial), and the lessons again from the settings (replay_tutorial).
// The first bot after the sign-in: it lands, the others at the edges (Jarvis and a provider's own screen: their hint
// line says hello), then the lessons. Each waits for its gesture on the real screen, which does the tutorial's thing,
// not the app's: a tap starts no conversation (rings spread from the face), a swipe sideways turns the bot page (which
// stays), the swipe down brings the quick panel down with the finger and lets it go back, the hold opens the settings.
// The last lesson is over them (over_settings): the side button, Back/Sleep, leaves them (and in a conversation,
// mutes; held, hangs up); it is done when they are left.
// Each lesson starts by showing its gesture: a ghost finger does it and the puck plays along. Then it waits; 6 s
// without the gesture, or a gesture that isn't it, and the ghost shows it again (none for the button, whose place on
// the rim is marked instead). A done lesson pops a mint check where its words were, its segment on the rim fills, and
// the next one starts. Skip, whose touch area reaches the lower edge and where no gesture counts, or the button's
// short press ends them; the end says where to play them again.
// The marks (rings, arcs, chevrons) are thick and drawn over a black keyline in a glow of their colour, so they read
// on a bot of any colour. On the bot pages the tutorial draws its own words, one line: the gesture and what it's for;
// elsewhere they are the mode's own status line (ui.cpp show_status), and the status label stays hidden while the
// tutorial draws them (own_caption). The object is over the home screens and the status, under the quick panel, and
// takes every touch while it shows.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "paint.h"
#include "ui_parts.h"

using namespace paint;

namespace {

enum class Stage { Off, Arrival, Lesson, Done };
enum class Lesson { Tap, Swipe, Down, Hold, Back };

constexpr uint32_t MOMENT_MS = 3000;       // each moment: the lab's 38 frames at 15 fps, and a breath
constexpr uint32_t MOMENT_ANIM_MS = 2533;
constexpr uint32_t DONE_MS = 4000;         // the end, unless a tap closes it first
constexpr uint32_t DONE_ANIM_MS = 1600;
constexpr uint32_t GHOST_AFTER_MS = 6000;  // a lesson without its gesture this long: the ghost hand again
constexpr uint32_t REPLAY_MS = 500;        // a gesture that isn't the lesson's: the ghost hand this soon after
constexpr uint32_t GHOST_MS = 2667, GHOST_HOLD_MS = 2933;
constexpr uint32_t SUCCESS_MS = 650;       // a lesson done: its check, then the next one
constexpr uint32_t BEAT_MS = 1333;         // a lesson's breathing
constexpr uint32_t FRAME_MS = 66;          // the animations at 15 fps, as the lab's
constexpr uint32_t RIPPLE_MS = 420, RIPPLE_GAP_MS = 140;  // a tap's two rings
constexpr uint32_t SONAR_EVERY_MS = 1700, SONAR_MS = 1150;  // the tap lesson's ring travelling out while it waits
constexpr uint32_t NUDGE_EVERY_MS = 2600, NUDGE_MS = 650;   // the swipe lesson: the pages nudged left, then right
constexpr float NUDGE_PX = 24;
constexpr uint32_t SHRINK_MS = 450;        // the swipe down: the bot makes room under the tab, and back
constexpr uint32_t SHAKE_MS = 420;         // the words shaking at a gesture that isn't the lesson's
constexpr int SLOP = 12;
constexpr float PULL_LEARNT = 0.15f;       // the panel this far down: the swipe down counts
constexpr int SKIP_TOP = H - 92, SKIP_HALF = 100;  // Skip's touch area: to the lower edge, 92 px high
constexpr uint32_t SKIP_FILL = 0x26262B;
constexpr uint32_t TRACK = 0x34343C;       // the hold's track, before it fills
constexpr float PLAIN_R = 110;             // a provider's screen without a disc: what the tap's rings go round
constexpr float CORE_R = 66;               // the HUD's core (ui.cpp HUD_CORE_R)
constexpr float FACE_SIZE = 208;           // a bot's face on its page, for ui::draw_face (meet's)
constexpr float FACE_R = 98;               // what the marks go round on the bot pages
constexpr float SMALL_SIZE = 140, SMALL_Y = 222;  // the face while the swipe down's arrows are over it
constexpr float CAPTION_Y = 334;           // the bot pages' words, one line
constexpr float SKIP_Y = 380;              // the top of Skip on the bot pages
constexpr float RIM_R = 219;               // the lessons' segments round the bottom of the rim
constexpr float SEG_STEP = 12, SEG_HALF = 3.4f;  // degrees: a segment's place and half its length
// Where Back/Sleep is on the rim with the puck upright, in degrees as LVGL's (0 = 3 o'clock, clockwise): the side
// button's lesson marks it there.
constexpr float BUTTON_DEG = 0;
constexpr float GLOW_OPA = 0.28f;          // a mark's glow, of its own colour

lv_obj_t* s_obj = nullptr;
Stage s_stage = Stage::Off;
uint32_t s_at = 0, s_frame_at = 0;
std::string s_say;   // the hello off the bot pages: the arrival's caption
Lesson s_list[5];
int s_n = 0, s_i = 0;
uint32_t s_wait_from = 0;  // the lesson has waited since then (its start, the last touch, the last ghost)
uint32_t s_done_at = 0;    // its gesture came (0: not yet)
uint32_t s_ghost_at = 0;   // the ghost hand shows it (0: not)
uint32_t s_replay_at = 0;  // a gesture that wasn't it: the ghost hand from then (0: none)
uint32_t s_shake_at = 0;   // the words shake from then (0: not)
uint32_t s_lesson_at = 0;  // the lesson began then
bool s_opened = false;     // the hold lesson opened the settings
uint32_t s_paused_at = 0;  // a notice came over it then: its clocks wait (0: none)
float s_nudged = 0;        // the pages nudged this far (ui::nudge_pages), by the swipe lesson's hint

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
bool own_screen() { return !bot_pages() && !hud(); }
float ring_r() { return disc() ? (float)ui::disc_scene()->disc_r : PLAIN_R; }  // off the pages and the HUD
uint32_t ink() { return disc() ? ui::disc_scene()->ink : WHITE; }
float face_y() { return bot_pages() ? ui::face_y() : CY; }
// What the marks go round: a bot's face, the HUD's core, a provider's disc or the middle of its screen.
float round_r() { return bot_pages() ? FACE_R : hud() ? CORE_R : ring_r(); }
Lesson lesson() { return s_list[std::clamp(s_i, 0, std::max(0, s_n - 1))]; }
float since(uint32_t t) { return (float)lv_tick_elaps(t); }
int fade(float t, float in0, float in1, float out0, float out1) {
    return (int)(255 * seg(t, in0, in1) * (1 - seg(t, out0, out1)));
}
// The tutorial's own colour (its arrows, the tap's and the hold's rings), light for marks on black and deep for a ring
// over a face:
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
// The marks' colour: the accent's light one, the HUD's cyan over the HUD.
uint32_t mark_c() { return hud() ? HUD_CYAN : accent().light; }

// What the button does in a conversation, in the last lesson's words.
constexpr const char* IN_A_CALL = "In a call: mute, or hold to hang up";

float beat() { return 0.5f - 0.5f * std::cos((float)(lv_tick_get() % BEAT_MS) / BEAT_MS * 2 * PI); }
float loop(uint32_t every = BEAT_MS) { return (float)(lv_tick_get() % every) / every; }
// The j-th of a row of chevrons lit: each in turn, in the gesture's direction.
float wave(int j) { return std::max(0.0f, std::cos(2 * PI * ((float)lv_tick_get() / 1000 * 1.15f - j * 0.2f))); }
uint32_t ghost_ms() { return lesson() == Lesson::Hold ? GHOST_HOLD_MS : GHOST_MS; }

// A lesson's words: the gesture and what it's for. The HUD's on one line in its lettering, clear of its dots.
const char* caption_of(Lesson l) {
    switch (l) {
        case Lesson::Tap: return "Tap to talk";
        case Lesson::Swipe: return "Swipe for more bots";
        case Lesson::Down: return bot_pages() ? "Swipe down: quick panel" : "Swipe down";  // one line under a disc too
        case Lesson::Hold: return hud() ? "Hold" : "Hold for Settings";
        default: return hud() ? "Back" : "Side button: back";
    }
}

// The swipe down's handle: the pull tab (the bot pages, a plain screen) and the HUD's marker at 12 o'clock are the
// mode's own, and the arrow comes out under them; round a disc without the tab the lesson draws one.
bool own_handle() { return !disc() || ui::tab_home(); }
float arrow_y() { return ui::tab_home() ? 80 : hud() ? 52 : 40; }

void redraw() {
    if (s_obj) lv_obj_invalidate(s_obj);
}
void redraw(float x0, float y0, float x1, float y1) {
    const lv_area_t a = {(int32_t)std::max(0.0f, x0), (int32_t)std::max(0.0f, y0), (int32_t)std::min((float)W, x1),
                         (int32_t)std::min((float)H, y1)};
    lv_obj_invalidate_area(s_obj, &a);
}

// ---- drawing ------------------------------------------------------------------------------------------------------

// A mark: its colour over a black keyline 4 px each side, in a glow of its colour, so it has an edge on any bot.
void mark_ring(Painter& p, float x, float y, float r, float w, uint32_t c, int opa = 255) {
    p.ring(x, y, r, w + 14, c, (int)(opa * GLOW_OPA));
    p.ring(x, y, r, w + 8, BLACK, opa);
    p.ring(x, y, r, w, c, opa);
}
void mark_arc(Painter& p, float x, float y, float r, float w, float a0, float a1, uint32_t c, int opa = 255) {
    p.arc(x, y, r, w + 14, a0, a1, c, (int)(opa * GLOW_OPA));
    p.arc(x, y, r, w + 8, a0, a1, BLACK, opa);
    p.arc(x, y, r, w, a0, a1, c, opa);
}
void mark_chevron(Painter& p, float x, float y, float size, Dir d, float w, uint32_t c, int opa = 255) {
    p.chevron(x, y, size, d, w + 10, c, (int)(opa * GLOW_OPA));
    p.chevron(x, y, size, d, w + 6, BLACK, opa);
    p.chevron(x, y, size, d, w, c, opa);
}
// Round a capsule (the status tab): the same, outside its edge.
void mark_capsule(Painter& p, float x, float y, float w, float h, uint32_t c, int opa = 255) {
    p.frame(x - 14, y - 14, w + 28, h + 28, h / 2 + 14, 6, c, (int)(opa * GLOW_OPA));
    p.frame(x - 8, y - 8, w + 16, h + 16, h / 2 + 8, 8, BLACK, opa);
    p.frame(x - 6, y - 6, w + 12, h + 12, h / 2 + 6, 4, c, opa);
}

// The ghost finger: a fingertip on the glass, with its shadow; pressed, a ring where it touches.
void fingertip(Painter& p, float x, float y, float press, int opa) {
    if (opa <= 0) return;
    if (press > 0) p.ring(x, y, 33 + 6 * press, 3, WHITE, (int)(opa * 0.5f * press));
    p.disc(x, y + 6, 29, BLACK, opa / 2);
    const float r = 26 * (1 - 0.12f * press);
    p.disc(x, y, r, WHITE, opa * 242 / 255);
    p.ring(x, y, r, 2, BLACK, opa / 5);
}
// Where a dragging finger has been: fading dots behind it, from (x0, y0).
void trail(Painter& p, float x0, float y0, float x1, float y1, int opa) {
    const float d = std::hypot(x1 - x0, y1 - y0);
    if (opa <= 0 || d < 8) return;
    const float ux = (x0 - x1) / d, uy = (y0 - y1) / d;
    for (int k = 1; k <= 5; k++) {
        const float at = std::min(d, k * 22.0f);
        p.disc(x1 + ux * at, y1 + uy * at, 22 - 3.0f * k, WHITE, opa * (6 - k) / 20);
        if (at >= d) break;
    }
}

// The first bot lands with a small bounce, the others wait at the edges: which is already the swipe (tutorial-0-bot).
void meet(Painter& p, float t) {
    p.fill(BLACK);
    const int page = ui::page(), n = ui::page_count();
    const float fy = ui::face_y(), in = seg(t, 0.05f, 0.40f);
    const float s = in < 1 ? ease(in) * (1 + 0.12f * std::sin(in * PI)) : 1;
    ui::draw_face(p.L, page, CX, fy, FACE_SIZE * s, LV_OPA_COVER);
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

// The lessons' segments round the bottom of the rim: done ones mint, this one white, the rest dark. fill: this one
// turning mint from its left end (0..1), flash: its glow as it does.
void rim(Painter& p, int cur, float fill = 0, float flash = 0) {
    for (int i = 0; i < s_n; i++) {
        const float m = 90 + ((s_n - 1) / 2.0f - i) * SEG_STEP;
        const bool now = i == cur;
        p.arc(CX, CY, RIM_R, now ? 8 : 6, m - SEG_HALF, m + SEG_HALF, i < cur ? MINT : now ? WHITE : G4);
        if (now && fill > 0) p.arc(CX, CY, RIM_R, 8, m + SEG_HALF - 2 * SEG_HALF * fill, m + SEG_HALF, MINT);
        if (now && flash > 0) p.arc(CX, CY, RIM_R, 20, m - SEG_HALF, m + SEG_HALF, MINT, (int)(97 * flash));
    }
}

// A check popping (k 0..1, with a little overshoot): a lesson done.
void pop_check(Painter& p, float x, float y, float k) {
    if (k <= 0) return;
    const float s = k < 1 ? ease(k) * (1 + 0.18f * std::sin(k * PI)) : 1;
    p.ring(x, y, 26 * s, 5, MINT);
    p.check(x, y + 1, 30 * s, 6, MINT);
}

// The bot pages' words: one line, in the biggest letters that fit, down to the user's text size (Smaller keeps its
// own), else in the user's size on two lines.
void words(Painter& p, const char* s, float y, uint32_t c, int opa, float dx = 0) {
    const float room = 2 * chord(y, 12);
    const lv_font_t* f = text_font();
    if (text_size() > 0)
        for (const lv_font_t* big : {&font_rsvp_38, &font_ui_32, &font_ui_30})
            if (text_line_h(big) >= text_line_h() && p.text_w(s, big) <= room) {
                f = big;
                break;
            }
    if (p.text_w(s, f) > room) p.text(CX + dx, y, two_lines(p, s, room, f).c_str(), c, f, opa);
    else p.text(CX + dx, y, s, c, f, opa);
}

// Which lesson, its words on the bot pages (a check once it is done), and the way out: a button whose touch area
// reaches the lower edge. Jarvis in the HUD's lettering and colours, its dots inside its ring; on a provider's own
// screen lower and smaller, under its hint line (the lesson's caption).
void chrome(Painter& p) {
    const float k = s_done_at ? since(s_done_at) : 0;
    const int lh = text_line_h();
    const char* cap = caption_of(lesson());
    // The HUD and a provider's own screen keep their dots: the HUD's inside its ring, the other under its hint line.
    if (!bot_pages()) {
        float y = 354;
        if (own_screen()) {
            const float hy = ui::custom_scene()->hint_y;
            y = std::max(hy + 43.0f, hy - lh / 2.0f + wrapped_h(cap, 380) + 12.0f);
        }
        const int done = s_done_at ? s_i : s_i - 1;
        for (int i = 0; i < s_n; i++) {
            const bool cur = i == s_i, d = i <= done;
            const uint32_t off = hud() ? HUD_CYAN : G4;
            p.disc(CX + (i - (s_n - 1) / 2.0f) * 22, y, cur ? 6 : 4, d ? MINT : cur ? WHITE : off, d || cur || !hud() ? 255 : 110);
        }
        if (own_screen()) {
            const float sh = std::min(42.0f, std::max(32.0f, (float)lh + 6.0f));
            const float sw = std::max(112.0f, p.text_w("Skip") + 48.0f);
            const float st = std::min(y + 10.0f, H - sh - 16.0f);
            p.rect(CX - sw / 2, st, sw, sh, sh / 2, SKIP_FILL);
            p.text(CX, st + sh / 2, "Skip", WHITE);
            return;
        }
        p.rect(CX - 62, 382, 124, 46, 23, HUD_SHEET);
        p.frame(CX - 62, 382, 124, 46, 23, 2, HUD_CYAN, 160);
        p.text(CX, 405, "SKIP", HUD_CYAN, &font_hud_24, 255, 0, 2);
        return;
    }
    rim(p, s_i, s_done_at ? ease(seg(k, 0, 260)) : 0, s_done_at ? seg(k, 200, 280) * (1 - seg(k, 280, 600)) : 0);
    const float sh_t = s_shake_at ? since(s_shake_at) : SHAKE_MS;
    const float dx = sh_t < SHAKE_MS ? 10 * std::sin(sh_t / 28) * (1 - sh_t / SHAKE_MS) : 0;
    words(p, cap, CAPTION_Y, WHITE, s_done_at ? (int)(255 * (1 - seg(k, 0, 200))) : 255, dx);
    if (s_done_at) pop_check(p, CX, CAPTION_Y, seg(k, 40, 300));
    const float sh = std::max(44.0f, (float)lh + 8.0f);
    const float sw = std::max(124.0f, p.text_w("Skip") + 52.0f);
    const float st = std::min(SKIP_Y, H - sh - 34.0f);
    p.rect(CX - sw / 2, st, sw, sh, sh / 2, SKIP_FILL);
    p.text(CX, st + sh / 2, "Skip", WHITE);
}

// One ring spreading from the face, k 0..1 of the way (a tap's answer).
void ripple(Painter& p, float k) {
    if (k <= 0 || k >= 1) return;
    const int o = (int)(255 * (1 - k));
    const bool tight = !bot_pages();  // as the lesson's ring
    const float r = round_r() + (tight ? 5 : 13);
    p.ring(CX, face_y(), lerp(r, r + (tight ? 30 : 57), ease(k)), lerp(tight ? 8 : 10, 3, k), mark_c(), o);
}

// Where the ghost finger taps and holds: a little right of and below the face's middle.
lv_point_t finger_at() {
    if (hud()) return {CX + 14, CY + 22};
    return {CX + 20, (int32_t)face_y() + 30};
}

// The swipe down on the bot pages: the face smaller and lower, out of the way of the arrows under the tab (0..1).
// A room of two keeps its place: it has no one face to shrink.
float shrunk() {
    if (!bot_pages() || !ui::tab_home() || ui::face_y() < 160) return 0;
    const float k = ease(seg(since(s_lesson_at), 0, SHRINK_MS));
    if (lesson() == Lesson::Down) return k;
    if (lesson() == Lesson::Hold && s_i > 0 && s_list[s_i - 1] == Lesson::Down) return 1 - k;
    return 0;
}
// The face at its place for the lesson: drawn over the page's own (a black disc over it) while it is moved.
float lesson_face_y() { return lerp(face_y(), SMALL_Y, shrunk()); }
void moved_face(Painter& p) {
    const float k = shrunk();
    if (k <= 0) return;
    p.disc(CX, ui::face_y(), 122, BLACK);
    ui::draw_face(p.L, ui::page(), CX, lerp(ui::face_y(), SMALL_Y, k), lerp(FACE_SIZE, SMALL_SIZE, k),
                  (lv_opa_t)(255 * p.alpha));
}

// The swipe lesson's hint while it waits: the pages nudged left and back, then right and back. Its offset in px (the
// pages' content moves by it), and how far each way it is (0..1).
struct Nudge {
    float dx, l, r;
};
Nudge nudge() {
    if (lesson() != Lesson::Swipe || s_done_at || s_ghost_at || s_down) return {0, 0, 0};
    const float k = (float)(lv_tick_get() % NUDGE_EVERY_MS);
    const float l = std::sin(PI * ease(seg(k, 0, NUDGE_MS))), r = std::sin(PI * ease(seg(k, NUDGE_EVERY_MS / 2.0f, NUDGE_EVERY_MS / 2.0f + NUDGE_MS)));
    return {NUDGE_PX * (r - l), l, r};
}
// The bots before and after this one, peeking in at the edges (as at the arrival), dx px along with the pages.
void peeks(Painter& p, float dx, int opa) {
    const int page = ui::page(), n = ui::page_count();
    if (n < 2 || opa <= 0) return;
    const float fy = face_y();
    if (page + 1 < n || n >= 3) ui::draw_face(p.L, (page + 1) % n, CX + 252 + dx, fy, 150, (lv_opa_t)opa);
    if (page > 0 || n >= 3) ui::draw_face(p.L, (page - 1 + n) % n, CX - 252 + dx, fy, 150, (lv_opa_t)opa);
}

// The hold's ring: round the whole face, the HUD's core or a provider's disc.
float hold_r() { return hud() ? CORE_R - 8 : round_r() + (bot_pages() ? 16 : 8); }  // the HUD's inside its core

// What a lesson shows while it waits for you.
void you_try(Painter& p, Lesson l) {
    const float b = beat(), fy = lesson_face_y();
    const uint32_t c = mark_c();
    switch (l) {
        case Lesson::Tap: {  // a ring round the face, and a ring travelling out from it
            // Off the bot pages closer and thinner: clear of the HUD's word and a provider's hint line under the middle.
            const bool tight = !bot_pages();
            const float r = round_r() + (tight ? 5 + 3 * b : 13 + 4 * b);
            mark_ring(p, CX, fy, r, tight ? 8 : 10, c, (int)lerp(204, 255, b));
            const float k = (float)(lv_tick_get() % SONAR_EVERY_MS) / SONAR_MS;
            if (k < 1) p.ring(CX, fy, r + (tight ? 22 : 44) * ease(k), lerp(tight ? 6 : 9, 2, k), c, (int)(217 * (1 - k)));
            break;
        }
        case Lesson::Swipe: {  // the bots at the edges, the pages nudged toward them, a chevron each side
            const Nudge n = nudge();
            peeks(p, n.dx, 140);
            mark_chevron(p, 98 + n.dx - 4 * n.l, fy, 54, Dir::Left, 12, c, (int)lerp(153, 255, n.l));
            mark_chevron(p, W - 98 + n.dx + 4 * n.r, fy, 54, Dir::Right, 12, c, (int)lerp(153, 255, n.r));
            break;
        }
        case Lesson::Down:
            if (bot_pages() && ui::tab_home()) {  // the tab is the handle: outlined, three chevrons coming down from it
                const float tw = (float)status::tab_width();
                mark_capsule(p, CX - tw / 2, status::TAB_TOP, tw, status::TAB_H, c, (int)lerp(178, 255, b));
                const float k = shrunk();
                for (int j = 0; j < 3; j++)
                    mark_chevron(p, CX, 92 + j * 22 + 2 * wave(j), 34, Dir::Down, 7, c, (int)(k * lerp(90, 255, wave(j))));
                break;
            }
            if (!own_handle()) p.rect(CX - 24, 14, 48, 6, 3, c);
            mark_chevron(p, CX, arrow_y() + 10 * b, 48, Dir::Down, 9, c, (int)lerp(204, 255, b));
            break;
        case Lesson::Hold: {  // a track round the face that fills while a finger holds; until then a hint of it
            const float r = hold_r();
            mark_ring(p, CX, fy, r, 12, TRACK);
            const float k = loop(2200);
            mark_arc(p, CX, fy, r, 12, 270, 270 + 108 * ease(seg(k, 0, 0.45f)) + 1, c, (int)(230 * (1 - seg(k, 0.55f, 0.8f))));
            break;
        }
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
    const float fy = lesson_face_y();
    switch (l) {
        case Lesson::Tap: {
            chrome(p);
            p.alpha = 0.6f;
            you_try(p, l);
            p.alpha = 1;
            for (float start : {0.30f, 0.44f}) ripple(p, seg(t, start, start + 0.34f));
            const float press = ease(seg(t, 0.22f, 0.30f)) * (1 - ease(seg(t, 0.42f, 0.50f)));
            fingertip(p, f.x, f.y, press, fade(t, 0.05f, 0.15f, 0.62f, 0.72f));
            break;
        }
        case Lesson::Swipe: {
            chrome(p);
            const float n = ghost_nudge(t);
            peeks(p, -n, (int)(140 * (1 - seg(n, 0, 60))));
            const float x = lerp(350, 120, ease(seg(t, 0.22f, 0.62f)));
            const int o = fade(t, 0.08f, 0.18f, 0.64f, 0.74f);
            if (t > 0.22f && t < 0.66f) trail(p, 350, fy + 40, x, fy + 40, o);
            fingertip(p, x, fy + 40, 1, o);
            break;
        }
        case Lesson::Down: {
            p.alpha = under_dial();
            moved_face(p);
            chrome(p);
            p.alpha = 1;
            float y, fo;
            const float open = ghost_pull(t, &y, &fo);
            if (!own_handle()) p.rect(CX - 24, 18, 48, 6, 3, G2, (int)(255 * (1 - seg(open, 0, 0.05f))));
            if (fo > 0 && t < 0.62f) {
                trail(p, CX, 26, CX, y, (int)(255 * fo));
                fingertip(p, CX, y, 1, (int)(255 * fo));
            }
            break;
        }
        case Lesson::Hold: {  // the finger holds, the ring fills round the face, and a gear: what the hold opens
            moved_face(p);
            chrome(p);
            const float r = hold_r();
            mark_ring(p, CX, fy, r, 12, TRACK);
            const float held = seg(t, 0.20f, 0.52f) * (1 - seg(t, 0.74f, 0.84f));
            if (held > 0) mark_arc(p, CX, fy, r, 12, 270, 270 + 360 * held, mark_c());
            const float g = seg(t, 0.50f, 0.60f) * (1 - seg(t, 0.78f, 0.90f));
            if (g > 0) {
                const float s = g < 1 ? ease(g) * (1 + 0.15f * std::sin(g * PI)) : 1;
                p.disc(CX, fy, 44 * s, BLACK, (int)(150 * std::min(1.0f, g * 2)));
                p.gear(CX, fy, 22 * s, WHITE, (int)(255 * std::min(1.0f, g * 2)));
            }
            const float press = ease(seg(t, 0.12f, 0.20f)) * (1 - ease(seg(t, 0.74f, 0.80f)));
            fingertip(p, f.x, f.y, press, fade(t, 0.04f, 0.12f, 0.80f, 0.90f));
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
    moved_face(p);
    chrome(p);
    if (!s_done_at) you_try(p, l);
    else if (l == Lesson::Tap)
        for (int k = 0; k < 2; k++) ripple(p, (since(s_done_at) - k * RIPPLE_GAP_MS) / RIPPLE_MS);
    // A finger holding: the ring round the face fills for as long as a hold takes, full as the hold opens the settings.
    if (l == Lesson::Hold && s_down && !s_done_at && !s_in_skip && s_moved < SLOP)
        mark_arc(p, CX, lesson_face_y(), hold_r(), 12, 270, 270 + 360 * seg(since(s_down_at), 0, ui::HOLD_MS), mark_c());
}

// A small picture of each gesture, for the end: a tap, a swipe, a swipe down, a hold, the button.
void glyph(Painter& p, Lesson l, float x, float y, int opa) {
    switch (l) {
        case Lesson::Tap: p.ring(x, y, 12, 3.5f, G1, opa), p.disc(x, y, 4.5f, G1, opa); break;
        case Lesson::Swipe:
            p.chevron(x - 9, y, 16, Dir::Left, 3.5f, G1, opa);
            p.chevron(x + 9, y, 16, Dir::Right, 3.5f, G1, opa);
            break;
        case Lesson::Down: p.line(x - 9, y - 10, x + 9, y - 10, 3.5f, G1, opa), p.chevron(x, y + 4, 16, Dir::Down, 3.5f, G1, opa); break;
        case Lesson::Hold: p.arc(x, y, 12, 3.5f, 270, 540, G1, opa); break;
        case Lesson::Back: p.arc(x - 12, y, 20, 3.5f, -30, 30, G1, opa), p.chevron(x - 1, y, 12, Dir::Right, 3, G1, opa); break;
    }
}

// The end: marked as seen, the gestures once more, and where to find them again.
void finished(Painter& p, float t) {
    p.fill(BLACK);
    const float c = ease(seg(t, 0.05f, 0.35f));
    p.ring(CX, 150, 62 * c, 8, MINT);
    p.check(CX, 152, 58 * c, 9, MINT);
    const int o = (int)(255 * seg(t, 0.35f, 0.55f));
    const int lh = text_line_h(), big_h = text_line_h(&font_rsvp_38);
    const float head_y = 252;
    p.text(CX, head_y, "You're set", WHITE, &font_rsvp_38, o);
    const float gy = head_y + big_h / 2.0f + 30;
    for (int i = 0; i < s_n; i++)
        glyph(p, s_list[i], CX + (i - (s_n - 1) / 2.0f) * 54, gy, (int)(255 * seg(t, 0.45f + i * 0.05f, 0.6f + i * 0.05f)));
    p.text(CX, gy + 26 + lh, "Again any time:\nSettings \xE2\x86\x92 Tutorial", G1, text_font(), o);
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
        case Stage::Off: break;
    }
}

// ---- the stages ---------------------------------------------------------------------------------------------------

void cover_cb(lv_event_t* e) {
    if (tutorial::covers()) ui::set_covered(e);  // a moment's or the end's black over all of it
}

// The swipe lesson's nudge put back: the pages where they settled.
void unnudge() {
    if (s_nudged == 0) return;
    s_nudged = 0;
    ui::nudge_pages(0);
}

void show(Stage st) {
    const bool was = s_stage != Stage::Off;
    unnudge();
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
    unnudge();
    if (s_pulling) {
        status::tab_pull(0);
        shade::close(true);
    }
    if (s_opened) ui::close_settings();
    s_opened = false;
}

void begin(int i) {
    unnudge();
    s_i = i;
    s_done_at = s_replay_at = s_shake_at = 0;
    s_lesson_at = s_wait_from = lv_tick_get();
    s_ghost_at = lesson() == Lesson::Back ? 0 : s_lesson_at;  // each lesson starts by showing its gesture
    redraw();
    if (lesson() == Lesson::Back) wizard::refresh();  // its words go over the settings
    ui::caption_changed();
}

void finish() {
    leave_lessons();
    seen();
    show(Stage::Done);
}

// The end over: the home screen.
void after_done() { show(Stage::Off); }

void learnt() {
    s_done_at = lv_tick_get();
    s_replay_at = 0;
    stop_ghost();
    unnudge();
    redraw();
}

// A gesture that isn't the lesson's: the words shake, and the ghost shows it again.
void missed() {
    if (s_done_at) return;
    s_shake_at = lv_tick_get();
    s_replay_at = s_shake_at + REPLAY_MS;
    redraw(0, CAPTION_Y - 40, W, CAPTION_Y + 40);
}

void lesson_tick(bool frame) {
    const Lesson l = lesson();
    if (s_done_at) {
        const uint32_t d = lv_tick_elaps(s_done_at);
        if (frame && d < SUCCESS_MS + FRAME_MS) {
            if (l == Lesson::Tap) redraw(CX - 190, 0, CX + 190, 360);
            redraw(0, CAPTION_Y - 40, W, H);  // the check, the segment filling
        }
        // The hold's settings stay open into the next lesson (Back), which waits for them to be left.
        const uint32_t next = l == Lesson::Hold ? 300 : SUCCESS_MS;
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
        } else if (frame) {
            wizard::refresh_area(300, 160, W, 306);  // the chevrons and the button's mark breathing
        }
        return;
    }
    const uint32_t now = lv_tick_get();
    if (!s_down && ((s_replay_at && (int32_t)(now - s_replay_at) >= 0) || lv_tick_elaps(s_wait_from) >= GHOST_AFTER_MS)) {
        s_replay_at = 0;
        unnudge();
        s_ghost_at = now;
        redraw();
        return;
    }
    if (!frame) return;
    if (s_shake_at && lv_tick_elaps(s_shake_at) < SHAKE_MS + FRAME_MS) redraw(0, CAPTION_Y - 40, W, CAPTION_Y + 40);
    const float fy = lesson_face_y(), r = round_r();
    if (lv_tick_elaps(s_lesson_at) < SHRINK_MS + FRAME_MS && shrunk() > 0 && shrunk() < 1) return redraw();
    switch (l) {  // what moves, alone
        case Lesson::Tap: redraw(CX - r - 72, fy - r - 72, CX + r + 72, fy + r + 72); break;
        case Lesson::Swipe: {
            const Nudge n = nudge();
            if (n.dx != s_nudged) {
                s_nudged = n.dx;
                ui::nudge_pages(-n.dx);
                redraw();
            }
            break;
        }
        case Lesson::Down: redraw(CX - 160, 0, CX + 160, 150); break;
        case Lesson::Hold: redraw(CX - hold_r() - 26, fy - hold_r() - 26, CX + hold_r() + 26, fy + hold_r() + 26); break;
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
        case Stage::Lesson: break;
        default: return;  // a moment: to watch
    }
    const Lesson l = lesson();
    if (code == LV_EVENT_PRESSED) {
        stop_ghost();
        unnudge();
        s_replay_at = 0;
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
        else missed();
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
    } else {
        missed();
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
            unnudge();
        }
        return;
    }
    if (s_paused_at) {
        const uint32_t d = lv_tick_elaps(s_paused_at);
        s_paused_at = 0;
        for (uint32_t* t : {&s_at, &s_wait_from, &s_down_at, &s_lesson_at})
            *t += d;
        if (s_done_at) s_done_at += d;
        if (s_replay_at) s_replay_at += d;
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

bool own_caption() { return s_stage == Stage::Lesson && bot_pages(); }

void refresh() {
    if (shown()) redraw();
}

bool skip() {
    switch (s_stage) {
        case Stage::Off: return false;
        case Stage::Arrival:
        case Stage::Lesson: finish(); return true;
        default: show(Stage::Off); return true;
    }
}

// The last lesson, over the settings the hold opened (once their own ghost finger is done): the button, Back/Sleep,
// leaves them; in a conversation a press mutes and a hold hangs up. Its place on the rim is marked, chevrons
// pointing to it, the words under them.
void over_settings(Painter& p) {
    if (s_stage != Stage::Lesson || lesson() != Lesson::Back || s_done_at) return;
    const bool h = hud();
    const uint32_t c = mark_c();
    p.fill(BLACK, 240);
    const float b = beat();
    const float a = BUTTON_DEG * PI / 180, bx = CX + std::cos(a) * 128, by = CY + std::sin(a) * 128;
    for (int j = 0; j < 3; j++) {
        const float d = 4 * wave(j) + j * 32 - 32;
        mark_chevron(p, bx + std::cos(a) * d, by + std::sin(a) * d, 42, Dir::Right, 9, c, (int)lerp(90, 255, wave(j)));
    }
    mark_arc(p, CX, CY, 223, 12 + 3 * b, BUTTON_DEG - 12, BUTTON_DEG + 12, c);
    words(p, caption_of(Lesson::Back), 296, h ? HUD_ORANGE : WHITE, 255);
    const float room = 2 * chord(372, 20);
    const std::string call = p.text_w(IN_A_CALL) <= room ? std::string(IN_A_CALL) : two_lines(p, IN_A_CALL, room);
    p.text(CX, 356, call.c_str(), h ? HUD_CYAN : G2);
    if (bot_pages()) rim(p, s_i);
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
    show(Stage::Arrival);
    return true;
}

void replay_tutorial(const std::string& assistant) {
    wizard::close();
    if (!assistant.empty()) start_tutorial(assistant);
}

}  // namespace ui
