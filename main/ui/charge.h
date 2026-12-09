#pragma once
// The cable's moment (ui.h charge): lightning on the face when the cable goes in, a droop when it comes out, light
// rising through it when the battery is full. charge.cpp keeps the timing and draws the bolts and the flash over the
// home screen; each scene shakes and lights its own face from fx() (ui.cpp's bot pages and HUD, a provider's scene
// through ui::SceneView).

#include <cstdint>
#include "lvgl.h"

namespace charge {

void init(lv_obj_t* screen);  // its object, over the home screens and the tab, under the panels (after status::init)
void tick();                  // every home tick (33 ms)

// What the face does now: moved (dx, dy) px, grown by grow (times its size), lit 0..1 below the line `fill` of the way
// up it (0 its bottom, 1 its top). All 0, fill 1, but during the moment.
struct Fx {
    float dx = 0, dy = 0, grow = 0, lit = 0, fill = 1;
};
Fx fx();
// The moment moves the face, or did a moment ago: a scene that skips drawing an unchanged face draws it anyway.
bool moving();

}  // namespace charge

namespace ui {

// For charge.cpp, from ui.cpp: where the face (or the HUD's core, or a scene's middle) is and its colour, which the
// lightning lands on; and whether the home screen shows with nothing over it and no conversation.
struct Spot {
    float x, y, r;
    uint32_t color;
};
Spot avatar_spot();
bool home_clear();

}  // namespace ui
