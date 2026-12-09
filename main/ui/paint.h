#pragma once
// Immediate-mode drawing on the 466x466 round screen with LVGL's own primitives, from inside an object's draw event
// (LV_EVENT_DRAW_MAIN): rectangles, discs, arcs, lines, text, and the icons the puck's status and panels are made of.
// Used by status.cpp and on-device overlays/panels.

#include <cstdint>
#include <string>
#include "lvgl.h"
#include "shapes.h"  // the puck's fonts

namespace paint {

constexpr int W = 466, H = 466, CX = 233, CY = 233;
constexpr float PI = 3.14159265f;
constexpr float HOLD_RING_R = 227, HOLD_RING_W = 6;  // Painter::hold_ring
// A question's two buttons (Painter::answers, answer_at): this high, this far apart, and a tap answers on a button or
// this close to it. Each is as wide as its word and ANSWER_PAD each side of it, ANSWER_W at least (No and Yes are
// that). Their words are in the 38 px letters while the pair fits in ANSWER_ROOM, which keeps its round ends 30 px
// inside the screen's edge at its height, and otherwise in the 24 px ones ("On your phone").
constexpr float ANSWER_W = 120, ANSWER_H = 88, ANSWER_GAP = 24, ANSWER_SLOP = 12, ANSWER_PAD = 24, ANSWER_ROOM = 380;
// The words on them: what No and Yes do, where the question asks it (the settings' "Cancel" and "Join").
struct Answers {
    const char* no = "No";
    const char* yes = "Yes";
};

// The puck's colours (ui.cpp, main/web/portal.html). G2 is the floor for text (7.4:1 on black); G3..G5 are tracks,
// lines, fills and disabled shapes only.
constexpr uint32_t WHITE = 0xFFFFFF, G1 = 0xD0D0D0, G2 = 0x9A9A9A, G3 = 0x6A6A6A, G4 = 0x3A3A3A, G5 = 0x1C1C20,
                   BLACK = 0x000000, VIOLET = 0x9B7CFF, MINT = 0x5CF2C6, AMBER = 0xFFB020, RED = 0xFF453A,
                   GREEN = 0x4CD964, BOT = 0xF26B1D,  // BOT: the lab's demo bot
                   LILAC = 0xB9A3FF;  // the violet, lighter: an arrow that has to be seen on black
// The Jarvis HUD's (ui.cpp HUD_PAL holds its ring and core in each state; the cyan is the idle ring's): the lettering
// and the outlines, its orange, the fill of a sheet or button over it.
constexpr uint32_t HUD_CYAN = 0x48C8F2, HUD_ORANGE = 0xF5A425, HUD_SHEET = 0x061317;

enum class Dir { Up, Right, Down, Left };
enum class Wifi { Off, Weak, Fair, Good, Connecting, Lost };  // Off: nothing lit

// UI text size: 0 Smaller (24 px), 1 Normal (30 px, default), 2 Larger (32 px). text_font(size): that size's.
const lv_font_t* text_font();
const lv_font_t* text_font(int size);
int text_size();
void set_text_size(int size);
inline int text_line_h(const lv_font_t* f = nullptr) { return lv_font_get_line_height(f ? f : text_font()); }

// Text on the round screen: its lines broken as a label max_w wide breaks them, line_space between them, each centred
// on cx, the first one's top at y. How many lines it has (*lines), and how many of them, from the first, keep `inset`
// px inside the screen's circle, from the top of their capitals to the foot of their descenders. fits_round: all of
// them. For a layout whose words must not be cut by the screen's edge, at whatever text size.
int round_lines(const char* text, const lv_font_t* f, float max_w, float cx, float y, float inset, int line_space = 0,
                int* lines = nullptr);
bool fits_round(const char* text, const lv_font_t* f, float max_w, float cx, float y, float inset, int line_space = 0);

// One icon by name (icon()); bg: what is behind it (for icons that leave a gap around a slash).
enum class Icon {
    Mic, MicOff, Moon, SleepTimer, Spark, Qr, Gear, Wrench, Speaker, Sun, TextSize, Wifi, Words, Power, Speed, Replay,
    Check, Voice, Bot, Lock, CartAdd, Note, Info
};

// Drawing on a layer, in screen pixels. Angles as LVGL's: 0 = 3 o'clock, clockwise, so 270 is the top. opa 0..255.
struct Painter {
    lv_layer_t* L;
    float ox = 0, oy = 0;  // added to every position: a panel sliding in, an object not at the screen's origin
    float alpha = 1;       // multiplies every opacity: a fade
    bool mute = false;     // set by clip(): nothing is drawn

    // Draws only inside the rectangle until unclip(what this returned).
    lv_area_t clip(float x0, float y0, float x1, float y1);
    void unclip(const lv_area_t& old);

    void fill(uint32_t c, int opa = 255);  // the whole screen
    void rect(float x, float y, float w, float h, float radius, uint32_t c, int opa = 255);
    void frame(float x, float y, float w, float h, float radius, float border, uint32_t c, int opa = 255);
    void disc(float cx, float cy, float r, uint32_t c, int opa = 255);
    void ring(float cx, float cy, float r, float w, uint32_t c, int opa = 255);  // r: the middle of the stroke
    void arc(float cx, float cy, float r, float w, float a0, float a1, uint32_t c, int opa = 255, bool round = true);
    void line(float x0, float y0, float x1, float y1, float w, uint32_t c, int opa = 255, bool round = true);
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c, int opa = 255);
    // Text centred on (cx, cy); "\n" breaks lines. align: -1 left edge at cx, 0 centred, 1 right edge at cx.
    // f == nullptr uses text_font(). space: extra pixels between letters (the Jarvis HUD's lettering).
    void text(float cx, float cy, const char* s, uint32_t c, const lv_font_t* f = nullptr, int opa = 255,
              int align = 0, int space = 0);
    int text_w(const char* s, const lv_font_t* f = nullptr, int space = 0);
    // Text along a circle around (CX, CY), centred on `angle`; its feet toward the centre at the top of the screen
    // (inside = true) or away from it, for the bottom (inside = false), so it reads left to right both ways.
    void arc_text(float r, float angle, const char* s, uint32_t c, const lv_font_t* f = nullptr, int opa = 255,
                  bool inside = true);

    // Icons, centred on (cx, cy). size: the icon's height (the battery: its width).
    // wifi: Connecting lights one more arc for each quarter of t (0..1), the dot alone first.
    void wifi(float cx, float cy, float size, Wifi st, uint32_t c = WHITE, int opa = 255, float t = 0);
    void battery(float cx, float cy, float w, int pct, bool charging, uint32_t c = WHITE, int opa = 255);  // pct < 0: outline
    void bolt(float cx, float cy, float h, uint32_t c, int opa = 255);
    void gear(float cx, float cy, float r, uint32_t c, int opa = 255, uint32_t bg = BLACK);
    void wrench(float cx, float cy, float size, uint32_t c, int opa = 255);
    void cart_add(float cx, float cy, float size, uint32_t c, int opa = 255);
    void chevron(float cx, float cy, float size, Dir d, float w, uint32_t c, int opa = 255);
    void speaker(float cx, float cy, float size, uint32_t c, int opa = 255, int waves = 2);
    void sun(float cx, float cy, float size, uint32_t c, int opa = 255);
    void moon(float cx, float cy, float size, uint32_t c, int opa = 255, uint32_t bg = BLACK);
    void sleep_timer(float cx, float cy, float size, uint32_t c, int opa = 255);
    void qr(float cx, float cy, float size, uint32_t c, int opa = 255);
    void mic(float cx, float cy, float size, uint32_t c, int opa = 255, bool off = false);  // off: struck through
    void sparkle(float cx, float cy, float size, uint32_t c, int opa = 255);  // the assistant
    void check(float cx, float cy, float size, float w, uint32_t c, int opa = 255);
    void cross(float cx, float cy, float size, float w, uint32_t c, int opa = 255);  // an X: close
    // A handset struck through: end the call. size: its side; bg: behind it (the gap round the stroke).
    void hangup(float cx, float cy, float size, uint32_t c, int opa = 255, uint32_t bg = BLACK);
    void power(float cx, float cy, float size, uint32_t c, int opa = 255);
    void bot(float cx, float cy, float size, uint32_t c = BOT, int opa = 255);  // a round bot's resting face
    // A finger on the glass: a soft disc with a ring; press 0 (hovering) .. 1 (down).
    void finger(float cx, float cy, float press = 1, int opa = 255);
    // A hold on its way: a track round the bezel and a ring filling it clockwise from the top, fill 0..1.
    void hold_ring(float fill);
    // A question's two buttons round (cx, cy), No on the left and Yes on the right, Yes in its colour: the settings'
    // and the notices' alike. answer_at says which one a tap is on. pressed: the one a finger is down on (0 No, 1
    // Yes), drawn as a pressed button (pressed()).
    void answers(float cx, float cy, uint32_t yes = VIOLET, const Answers& words = {}, int pressed = -1);
};

// A button a finger is down on, before it lifts (the dial's, a question's): its fill lighter by PRESS_LIGHT and its
// size smaller by PRESS_SHRINK, so the touch shows at once. pressed() gives the fill.
constexpr float PRESS_LIGHT = 0.22f, PRESS_SHRINK = 0.05f;
uint32_t pressed(uint32_t fill);

// The button of Painter::answers(cx, cy, ..., words) under pt: 0 No, 1 Yes, -1 neither (the glass round them).
int answer_at(float cx, float cy, lv_point_t pt, const Answers& words = {});

void icon(Painter& p, Icon i, float cx, float cy, float size, uint32_t c, uint32_t bg = BLACK, int opa = 255);

// Text cut to w px with an ellipsis (dots), whole letters only.
std::string fit(Painter& p, std::string s, float w, const lv_font_t* f = nullptr, int space = 0,
                const char* dots = "\xE2\x80\xA6");
// The same, cut in the middle: both ends kept, where names often differ ("Office-Fl\xE2\x80\xA6or3-5G").
std::string fit_ends(Painter& p, const std::string& s, float w, const lv_font_t* f = nullptr);
// A line too long for its room scrolls, as a watch shows a long title: cut with an ellipsis, it waits `wait` ms, slides
// left at MARQUEE_PX_S until its end shows, rests there MARQUEE_REST_MS, comes back to its start and rests again; after
// `rounds` slides it stays at its start, cut. marquee_shift: how far it has slid t ms after it showed (0: at its start,
// or it fits). marquee_moving: whether it still slides or will, so its line is drawn again.
// A line's width without a layer to draw on (Painter::text_w's), for what decides whether to draw again.
int text_w_of(const char* s, const lv_font_t* f = nullptr, int space = 0);
constexpr float MARQUEE_PX_S = 40;          // as the settings' drum scrolls a long network's name (wizard.cpp)
constexpr uint32_t MARQUEE_REST_MS = 1200;
float marquee_shift(float text_w, float room, uint32_t t, uint32_t wait = 1200, int rounds = 2);
bool marquee_moving(float text_w, float room, uint32_t t, uint32_t wait = 1200, int rounds = 2);
// The line s in `room` px from its left edge x0, centred on cy, slid `shift` px left: at 0, cut to the room with an
// ellipsis (dots); else whole, clipped to the room, and with fade >= 0 (the colour behind it) its letters fade out
// over the last MARQUEE_FADE px of whichever edge cuts them.
constexpr float MARQUEE_FADE = 12;
void marquee_text(Painter& p, float x0, float cy, float room, const std::string& s, float shift, uint32_t c,
                  const lv_font_t* f = nullptr, int space = 0, const char* dots = "\xE2\x80\xA6", int32_t fade = -1);
// Text in up to two lines of w px each, whole: broken after a space in the second half of the first line, else
// between letters; too long even for two, the second line keeps the end (fit_ends' way). One line when it fits.
std::string two_lines(Painter& p, const std::string& s, float w, const lv_font_t* f = nullptr);
// Height of text wrapped to max_w px in font f (default: active UI text font).
int wrapped_h(const char* text, int max_w, const lv_font_t* f = nullptr);

// Easing for the animations: 0..1 in, 0..1 out. seg: where t is within [a, b], clamped to 0..1.
float ease(float t);
float seg(float t, float a, float b);
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
// Half the width of the screen's circle at height y, less `inset` pixels of margin from the edge.
float chord(float y, float inset = 0);

}  // namespace paint
