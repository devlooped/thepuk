#pragma once

#include <string>
#include <utility>
#include <vector>
#include "bots.h"
#include "lvgl.h"

LV_FONT_DECLARE(font_ui_24);
LV_FONT_DECLARE(font_ui_30);
LV_FONT_DECLARE(font_ui_32);
LV_FONT_DECLARE(font_rsvp_38);
// A value that fills the screen (a level in the settings): digits, '%' and a few signs only.
LV_FONT_DECLARE(font_ui_96);   // Inter SemiBold
#ifndef THEPUK_NO_JARVIS_HUD
LV_FONT_DECLARE(font_hud_24);
LV_FONT_DECLARE(font_hud_14);
LV_FONT_DECLARE(font_hud_72);  // the Jarvis HUD's typeface
#else
#define font_hud_24 font_ui_24
#define font_hud_14 font_ui_24
#define font_hud_72 font_ui_96
#endif

namespace shapes {

constexpr int IMG_SIZE = 168;  // rasterized size; drawn scaled

// Anti-aliased ARGB8888 body image for a shape/color pair (cached in PSRAM).
const lv_image_dsc_t* body(Shape shape, uint32_t rgb);
// Only these bodies stay (shape and colour, as given to body()): the ones the pages near the one on screen draw.
// The others' memory goes back, 112 KB each. From the UI's task, and not while it draws.
void keep(const std::vector<std::pair<Shape, uint32_t>>& used);

struct EyeLayout {
    float w, h;        // eye size, fraction of body size
    float spacing;     // distance between eye centers
    float y;           // vertical offset of the eye line from body center
    float look_x, look_y;  // resting gaze offset
};
EyeLayout eyes(Shape shape);

// Half-extent of the body image in body units (1 = legacy shapes; app shapes have stems/points beyond the body).
float span(Shape shape);
// How far the shape reaches up (top, negative) and down (bottom) from the body's middle, in half body sizes: a
// point drawn at y is y * size / 2 px from it. Plain shapes: -1 and 1; some app shapes reach further (the gem).
void reach(Shape shape, float* top, float* bottom);
// Colour actually used for the body (some app shapes have a fixed colour, e.g. pumpkin).
uint32_t body_color(Shape shape, uint32_t rgb);

// App avatar geometry for the setup portal: {"span":s,"shapes":{name:{"p":[[fill|"",svgPath],...],
// "e":[x,y,dx,w,h],"pin":"#rrggbb"}}} in body units x100 (even-odd fill, "" = bot colour). "{}" if not generated.
std::string avatars_json();

}  // namespace shapes
