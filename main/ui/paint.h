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

// The puck's colours (ui.cpp, main/web/portal.html).
constexpr uint32_t WHITE = 0xFFFFFF, G1 = 0xD0D0D0, G2 = 0x9A9A9A, G3 = 0x6A6A6A, G4 = 0x3A3A3A, G5 = 0x1C1C20,
                   BLACK = 0x000000, VIOLET = 0x9B7CFF, MINT = 0x5CF2C6, AMBER = 0xFFB020, RED = 0xFF453A,
                   GREEN = 0x4CD964, BOT = 0xF26B1D,  // BOT: the lab's demo bot
                   LILAC = 0xB9A3FF;  // the violet, lighter: an arrow that has to be seen on black
// The Jarvis HUD's (ui.cpp HUD_PAL holds its ring and core in each state; the cyan is the idle ring's): the lettering
// and the outlines, its orange, the fill of a sheet or button over it.
constexpr uint32_t HUD_CYAN = 0x48C8F2, HUD_ORANGE = 0xF5A425, HUD_SHEET = 0x061317;

enum class Dir { Up, Right, Down, Left };
enum class Wifi { Off, Weak, Fair, Good, Connecting, Lost };  // Off: nothing lit

// One icon by name (icon()); bg: what is behind it (the moon and the gear cut a hole of that colour).
enum class Icon { Mic, MicOff, Moon, Spark, Qr, Gear, Speaker, Sun, Wifi, Words, Power, Speed, Replay, Check, Voice, Bot, Lock, CartAdd };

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
    // space: extra pixels between letters (the Jarvis HUD's lettering).
    void text(float cx, float cy, const char* s, uint32_t c, const lv_font_t* f = &font_ui_24, int opa = 255,
              int align = 0, int space = 0);
    int text_w(const char* s, const lv_font_t* f = &font_ui_24, int space = 0);
    // Text along a circle around (CX, CY), centred on `angle`; its feet toward the centre at the top of the screen
    // (inside = true) or away from it, for the bottom (inside = false), so it reads left to right both ways.
    void arc_text(float r, float angle, const char* s, uint32_t c, const lv_font_t* f = &font_ui_24, int opa = 255,
                  bool inside = true);

    // Icons, centred on (cx, cy). size: the icon's height (the battery: its width).
    // wifi: Connecting lights one more arc for each quarter of t (0..1), the dot alone first.
    void wifi(float cx, float cy, float size, Wifi st, uint32_t c = WHITE, int opa = 255, float t = 0);
    void battery(float cx, float cy, float w, int pct, bool charging, uint32_t c = WHITE, int opa = 255);  // pct < 0: outline
    void bolt(float cx, float cy, float h, uint32_t c, int opa = 255);
    void gear(float cx, float cy, float r, uint32_t c, int opa = 255, uint32_t bg = BLACK);
    void cart_add(float cx, float cy, float size, uint32_t c, int opa = 255);
    void chevron(float cx, float cy, float size, Dir d, float w, uint32_t c, int opa = 255);
    void speaker(float cx, float cy, float size, uint32_t c, int opa = 255, int waves = 2);
    void sun(float cx, float cy, float size, uint32_t c, int opa = 255);
    void moon(float cx, float cy, float size, uint32_t c, int opa = 255, uint32_t bg = BLACK);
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
};

void icon(Painter& p, Icon i, float cx, float cy, float size, uint32_t c, uint32_t bg = BLACK, int opa = 255);

// Text cut to w px with an ellipsis (dots), whole letters only.
std::string fit(Painter& p, std::string s, float w, const lv_font_t* f = &font_ui_24, int space = 0,
                const char* dots = "\xE2\x80\xA6");

// Easing for the animations: 0..1 in, 0..1 out. seg: where t is within [a, b], clamped to 0..1.
float ease(float t);
float seg(float t, float a, float b);
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
// Half the width of the screen's circle at height y, less `inset` pixels of margin from the edge.
float chord(float y, float inset = 0);

}  // namespace paint
