#pragma once
// Alive (ui.h set_alive): on a bot page, the bot does small things by itself. alive.cpp chooses when, keeps the day's
// diary its dreams show, and draws what is not the face (a hand, rings on the glass, notes, a blush, the bot next door
// peeking in, a dream's bubble); the face itself moves through fx(), which the bot pages add to their pose (ui.cpp
// pose_for), as they do the cable's moment (charge.h).

#include <cstdint>
#include "lvgl.h"

namespace alive {

void init(lv_obj_t* screen);  // its object, over the home screens and the tab, under the panels (after charge::init)
void tick();                  // every home tick (33 ms)

// What the face does now: moved (dx, dy) px, grown by grow (times its size), turned by tilt degrees; its gaze toward
// (lx, ly) by look (0 its own .. 1 alive's); its eyes at least shut closed (0 open .. 1 closed). All 0 but in a moment.
struct Fx {
    float dx = 0, dy = 0, grow = 0, tilt = 0;
    float lx = 0, ly = 0, look = 0;
    float shut = 0;
};
Fx fx();
bool moving();  // something plays: the face is drawn every frame, dimmed or not

void pressed();         // a finger came down on the home screen, awake
bool tapped();          // that touch, as a tap: true when alive took it (it lit up, or went shy): no conversation
void settled(int page); // the pages settled on this one
void woke(bool touch);  // the screen came on: a touch woke it, or alive did, to knock
void dimmed();

}  // namespace alive

namespace ui {

// For alive.cpp, from ui.cpp: the home screen's bot pages with nothing over them, no conversation and nothing held
// still, whether the screen is dimmed or not; and whether it is.
bool home_quiet();
bool screen_dimmed();

}  // namespace ui
