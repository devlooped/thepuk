#pragma once

// Cache a bot's drawn shape or photo in its current pose so LVGL can copy it without redoing the transform.
// Here the picture is resampled into a buffer of its own only when its pose has changed enough to see (0.4 degrees,
// 0.6 px of size); between those, and all through a swipe (the poses hold still), a frame only copies it.
//
// A few buffers, the least recently used one remade for a new picture: the page on screen and the one sliding in.
// One that nothing has drawn for two seconds gives its memory back.

#include "lvgl.h"

namespace posed {

// `src` (RGB565A8 or ARGB8888) scaled by sx, sy and turned `rot` degrees about its pivot (pvx, pvy, in its own pixels), from the
// buffer kept under `slot` (any number that names this picture's place on screen: a page and a member of it).
// Returns the image to draw as it is, and in *ox, *oy where its top-left corner goes from the pivot's place on
// screen. nullptr: none to give (no memory, or every buffer is in this frame already): draw src LVGL's way.
// Call from a draw callback only (LVGL's task).
// `opaque_on_black`: pre-blends anti-aliased edges onto pure black and returns RGB565 (no alpha plane), so LVGL can
// blit rows with memcpy instead of per-pixel alpha blending. Use only when drawn over solid black with nothing behind.
const lv_image_dsc_t* get(uint32_t slot, const lv_image_dsc_t* src, float sx, float sy, float rot, int pvx, int pvy,
                          int* ox, int* oy, bool opaque_on_black = false);

// The same resampling into a buffer the caller keeps, for a picture with a cache of its own: *buf and *cap (0 at
// first) grow as needed (PSRAM; free *buf with heap_caps_free), *img is the pose (RGB565A8), and *ox, *oy where its
// top-left corner goes from the pivot's place on screen. The pivot may be outside the picture. False: none (no
// memory, an empty picture, or a pose too big), and *img is not to be drawn.
bool pose_into(const lv_image_dsc_t* src, float sx, float sy, float rot, int pvx, int pvy, uint8_t** buf, size_t* cap,
               lv_image_dsc_t* img, int* ox, int* oy);

// True if `slot` already has a cached pose for `src` (and refreshes its idle timestamp so it stays warm).
bool warm(uint32_t slot, const lv_image_dsc_t* src, bool opaque_on_black = false);

// Once before each frame (ui's tick): from now a pose may be remade. Not during a frame: its strips would show two.
void next_frame();

// Forgets every pose (the pages were rebuilt, a picture was replaced), and gives their buffers back.
void clear();

}  // namespace posed
