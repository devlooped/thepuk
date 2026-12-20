#pragma once
// What the parts of the UI share. ui.cpp keeps the home screens (bot pages, Jarvis HUD, a provider's own) and owns
// the gestures; status.cpp shows the puck's levels over them (ui.h set_levels); shade.cpp is the quick panel a swipe
// down opens over them (ui.h set_quick); wizard.cpp is the settings, over everything (ui.h show_settings);
// tutorial.cpp is the first minutes' moments and lessons, over the home screens and under the quick panel, which a
// lesson pulls down (ui.h start_tutorial).

#include <string>
#include "lvgl.h"
#include "paint.h"
#include "ui.h"

namespace ui {
Face face();       // the face as last set (ui.h set_face)
const CustomScene* custom_scene();  // the provider's scene showing (nullptr: the bot pages or the HUD)
// The custom scene showing, when it is drawn round a disc (CustomScene::disc_r): the overlays' dial, sizes and
// rings. nullptr otherwise: the bot pages, the HUD, or a custom scene the overlays treat as the bot pages.
const CustomScene* disc_scene();
bool tab_home();  // the home screen has the pull tab: every one but the Jarvis HUD
// A hold's ring fills round the edge (the top button held for setup, a finger held for the settings): the tab steps
// aside for it, as the ring passes over the tab's corners on a 466 px screen.
bool hold_ring_shown();
bool hint_shown(); // a hint or error is up (ui.h set_status)
bool mic_off();    // the microphone is off (set_call_buttons): the call's Mute, the tab's glyph, the HUD's MIC OFF
bool in_conversation();  // a conversation is on (set_call_buttons): the settings' questions say what it costs
// What shows pressed under a finger now (UI scripts): "face", a quick panel's button ("mute", "sleep", "assistant",
// "setup", "settings", "wifi", "x"), a question's "no" or "yes"; "" for nothing.
std::string pressed();
const Callbacks& callbacks();
// The home screen's bot pages with nothing over them, no conversation and nothing held still, whether the screen is
// dimmed or not; and whether it is.
bool home_quiet();
bool screen_dimmed();
bool pages_moving();  // a swipe between the pages is on, or they are still settling from one
void panel_changed();  // the quick panel showed or went: what shares the screen with it follows
void clear_overlays(); // the pull, the quick panel, the settings, the chooser and the tutorial (unseen) go at once
std::string hud_letters(const std::string& s);  // in the HUD's letters: capitals, digits, space and % ' - . ?
void caption_changed();  // the tutorial's caption (tutorial::caption) came or went: the status line follows
// Normal mode, for the tutorial: the bot page idx's face drawn at another place and size (a group's front member), the
// colour of the page shown, where its face rests with a line under it, and the pages moved px sideways from where they
// settled (0 puts them back), as a finger would.
void draw_face(lv_layer_t* layer, int idx, float cx, float cy, float size, lv_opa_t opa);
uint32_t page_color();
float face_y();
void nudge_pages(float px);
// The swipe down from the top of a home screen (ui.cpp; the tutorial's lesson takes it the same way). What a finger
// that pressed at y0 makes of a move dx, dy px from there: not yet known, a pull, or not one for the rest of the press.
enum class PullIs { Maybe, Yes, No };
PullIs pull_judge(int y0, int dx, int dy);
// A pull dy px down: the tab stretches (normal mode), then the panel follows (shade::follow); how far it is open.
float pull_follow(int dy);
// A swipe between bots: the pages dragged this far sideways, the finger lifting turns to the next one (the tutorial's
// lesson takes as much). At 40 px, 3 mm, a hand holding the puck turned them.
constexpr int SWIPE_PX = 70;
// Press and hold (the settings): this long. LVGL's 400 ms is short enough that a slow tap counts, all the more when a
// busy frame delays reading the touch.
constexpr uint32_t HOLD_MS = 700;
}  // namespace ui

namespace status {

void init(lv_obj_t* screen);  // the tab, over the home screens (after them)
void tick();                  // every home tick (33 ms), whatever the scene
void refresh();               // the scene, the layout, the face or a hint changed
void woke();                  // ui::woke(): the glance
void glance_off();            // the cable woke the screen: its moment shows, not the glance

// The tab's capsule with the Wi-Fi and the battery in it: this far from the top edge, this high, this wide (wider
// while it charges, shows a mic-off glyph or says a low percent).
constexpr int TAB_TOP = 18, TAB_H = 44, TAB_W = 124;
int tab_width();  // the capsule's drawn width right now, for the tap area

const ui::Levels& levels();
bool levels_set();  // the app has told them (ui::set_levels) since the start
// For 2 s after ui::woke() while no conversation is on: the levels show big (the glance over the tab; Jarvis: PWR
// and the percent under the state word).
bool glance();
bool battery_low();  // levels().battery_low()
// The Wi-Fi icon for a level; connecting, its fan lights one more arc every 300 ms: which (-1: not connecting), and
// the same as paint::Painter::wifi's t.
paint::Wifi fan(ui::Wifi w);
int fan_step();
float fan_t();
int news_y();        // the middle of a bot's answer dot: under the tab
bool news_shown();   // not over the glance, nor in a conversation (where the transcript is)

// Normal mode: a finger at the top edge stretches the tab by px (the start of a swipe down); 0 lets it go.
void tab_pull(float px);
// The tab knocked (dx, dy) px out of place, its Wi-Fi showing `bars` lit (1..3; -1: its own level), for an extension
// that plays with it. All 0 and -1 lets it be.
void tab_bump(float dx, float dy, int bars);
// Where the tab's Wi-Fi icon is drawn now: its middle; false when the tab shows none.
bool wifi_spot(float* x, float* y);

}  // namespace status

namespace tutorial {

void init(lv_obj_t* screen);  // over the home screens and the status, under the quick panel
void tick();                  // every home tick: the moments' and lessons' time and animation
void refresh();               // drawn again whole (text size changed)
void dimmed();                // the screen dimmed or went off: what shows goes (the lessons as seen)
bool shown();                 // its object takes every touch
bool covers();                // a moment or the end: black over all of the home screen
const char* caption();        // the lesson's words for the status line (nullptr: none)
bool own_caption();           // it draws the words itself (the bot pages): the status label stays hidden
void over_settings(paint::Painter& p);  // drawn last by the settings: the Back/Sleep lesson's words, while it waits
void end();                   // ui::clear_overlays(): what shows goes, the lessons not as seen
bool skip();                  // ui::back(): the lessons skipped to their end, a moment or the end closed;
                              // false when none showed

}  // namespace tutorial

namespace shade {

void init(lv_obj_t* screen);  // over the home screens, the status and the tutorial (after them)
void tick();                  // every home tick: it settles, and closes after 15 s untouched
// The swipe down: a finger that started on the home screen holds it open 0..1, then lets go (past 15% it opens
// by itself, else it goes back).
void follow(float open);
void let_go();
void open();  // a tap on the tab: it comes down by itself, as a pull let go does
void close(bool animate);
bool shown();   // open or moving: its object takes every touch
bool moving();  // a finger on it, or settling
const char* pressed();  // the button shown pressed (ui::pressed's names), or nullptr
bool covers();  // open and opaque black (every home screen except the Jarvis HUD): nothing under it needs drawing
// How far the dial is open, 0..1 (eased). The home screen's middle shrinks by it to the dial's (ui::DISC_DIAL): a
// bot's face, the HUD's core, a provider's disc (SceneView::panel).
float disc();
void set(const ui::Quick& q);
const ui::Quick& quick();  // as last set
void refresh();            // redraw when external state it reflects (in_conversation, text size) changed
// The tutorial's ghost hand pulls it to open (0 lets it go back), without controls; false once a finger touched it,
// which stops the ghost.
bool demo(float open);

}  // namespace shade

namespace lockscreen {

void init();           // on LVGL's top layer: over the home screens, the settings and the notices
void tick();           // every home tick: the PIN going out, the digit's flash, the shake, the countdown
void refresh();        // drawn again whole (text size changed)
void raise();          // back over a notice that just showed (ui.h show_notice)
void asleep(bool on);  // the screen is dim or off (ui::dimmed), or back (ui::woke)

}  // namespace lockscreen

namespace wizard {

void init(lv_obj_t* screen);  // over everything else (after the shade)
void tick();                  // every home tick: a page's slide, the drum settling, the finger, the minute's time-out
void set(const ui::SettingsView& v);
void open(bool first);
bool close();   // false if it wasn't open
bool shown();   // its object takes every touch
bool covers();  // it shows: its black is over all of it, so nothing under it needs drawing
void refresh();  // drawn again whole (what tutorial::over_settings puts over it changed)
void refresh_area(int x0, int y0, int x1, int y1);  // that part of it drawn again (what moves over it)
void open_one(const std::string& title);  // the Assistant page alone: the assistant chooser (ui.h show_assistants)
bool close_one();  // the chooser, if it is what shows and isn't activating; false otherwise
bool back();       // ui::back(): as a sideways swipe; false if they weren't open
bool asking();     // a page asks No or Yes ("Switch to ...?", "Restart the puk?")
std::string failed();  // what a join or a switch that didn't happen says over the drum ("": nothing)
int pressed();         // a question's button shown pressed: 0 No, 1 Yes, -1 none

}  // namespace wizard
