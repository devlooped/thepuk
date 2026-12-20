#pragma once

#include <stdint.h>

#include <optional>
#include <string>
#include <vector>
#include "bots.h"

typedef struct _lv_event_t lv_event_t;
typedef struct _lv_obj_t lv_obj_t;
typedef struct _lv_layer_t lv_layer_t;

namespace ext {
struct PageRenderer;
}
namespace ring {  // ring.h
enum class Dot : uint8_t;
enum class Blink : uint8_t;
struct State;
}

// All functions must be called with the LVGL lock held (board::LvLock),
// except from inside LVGL callbacks where it is already held.
namespace ui {

enum class Layout { Brief, Convo };
enum class Face { Idle, Listen, Think, Speak };

// What the quick panel's controls ask of the app (ui/shade.cpp; a swipe down from the top of a home screen opens it).
enum class Action {
    Mute,       // the microphone off, or back on, until it's turned back on: the quick panel's and the call's Mute
    HangUp,     // the call's Hang up button: the conversation ends and the voice call hangs up
    Sleep,      // standby, as the top button's short press
    Assistant,  // switch to the other assistant, or choose among them (show_assistants)
    Setup,      // the setup page's QR (also the settings' Setup page and Wi-Fi's "Add with phone")
    Settings,   // the settings (show_settings)
    Restart,    // the settings' Restart page, its "Restart the puk?" answered Yes
    Extra,      // optional extension action page (Setting::Extra)
    Wifi,       // the settings lock's Wi-Fi button (Quick::wifi): the Wi-Fi page alone, for guests
    Tutorial,   // the settings' Tutorial page: its lessons again (replay_tutorial)
};

// The settings (ui/wizard.cpp), in the order their list has them; the app says which there are (SettingsView).
// Tutorial plays the tutorial's lessons again (Action::Tutorial).
// Toggle1..3 are on/off settings of an extension's own (SettingsView::toggles). Extra is an optional extension action
// page (Action::Extra). About only shows what the puk runs (SettingsView::about).
enum class ToggleIcon { Spark, Note, Speed };  // an extension's on/off setting: its glyph in the list
enum class Setting { Volume, Brightness, TextSize, Speed, Assistant, Wifi, Sleep, Words, Interrupt, Sounds, Toggle1, Toggle2, Toggle3, Voice, SetupPage, Extra, Tutorial, About, Restart };

struct Callbacks {
    void (*on_page)(int index);    // settled on a new bot page
    void (*on_tap)();
    void (*on_long_press)();
    // As a finger moves them, unsaved: the dial's arcs, the settings' Volume and Brightness pages.
    void (*on_volume)(int volume);
    void (*on_brightness)(int brightness);
    void (*on_save)();                      // a finger left an arc: the levels are final
    void (*on_assistant)(int index);        // the assistant chooser: one was tapped (show_assistants' names index)
    void (*on_action)(Action a);            // a control of the quick panel, or an action of the settings' pages
    // A setting's page set a value, to apply and save: at a tap's step, or once when a dragging finger lifts; the
    // Assistant page's only once its question ("Switch to ...?") is answered Yes, and it shows "Activating ..." until
    // SettingsView::assistant is that one; the Wi-Fi page's the same way ("Join ...?", "Joining ..." until
    // SettingsView::network is that one). A level's value (speed in hundredths), a list's index into SettingsView's
    // choices (the assistants: provider::all()'s; the Wi-Fi page: networks'), 0 or 1 for off or on.
    void (*on_setting)(Setting s, int value);
    void (*on_tutorial)();      // the tutorial ended, was skipped or gave way to the screen dimming: it is seen
    void (*on_panel_labels)();  // the quick panel's first-open arc labels showed: remembered in settings
    // The screen lock's keypad (show_lock): a finger on it (it keeps the screen on, and wakes it from dim), and the 4
    // digits typed.
    void (*on_lock_touch)();
    void (*on_pin_key)();  // a digit typed (the app's tick)
    void (*on_pin)(const std::string& pin);
    void (*on_answer)(bool yes);  // a question's No or Yes was tapped (show_question)
};

// What an extension makes the face on the home screen do now, added to its pose (ext::HomeBot::fx): moved (dx, dy)
// px, grown by grow (times its size), turned by tilt degrees; its gaze toward (lx, ly) by look (0 its own .. 1 the
// extension's); its eyes at least shut closed (0 open .. 1 closed); grey by grey (0 its colour .. 1 grey) above the
// line its colour has come back to, colour of the way up it (0 its bottom). All 0: as it is.
struct FaceFx {
    float dx = 0, dy = 0, grow = 0, tilt = 0;
    float lx = 0, ly = 0, look = 0;
    float shut = 0;
    float grey = 0, colour = 0;
};

void init(const Callbacks& cb);
void build();                      // (re)create pages from bots::all()
int page();
int page_count();
void set_news(const std::vector<std::string>& agent_ids);  // a dot on those bots' pages: an answer is waiting
void go_to(int index, bool animate);

// What fills the screen, chosen by the active provider (provider.h): the bot pages to swipe through, the Jarvis
// HUD, or a screen the provider draws itself (Custom).
enum class Scene { Bots, Jarvis, Custom };

// How the bot pages draw a bot. Grok: built-in avatars. Custom: extension-provided page renderer (ext.h).
// Set by the app from the active provider (Provider::page_style) before build().
enum class PageStyle { Grok, Custom };
void set_page_style(PageStyle s);
PageStyle page_style();
// Override displayed voice levels (mic: yours, out: the assistant's, 0..1); negative restores live audio levels.
void set_level_override(float mic, float out);
// Freeze idle motion and snap easing transitions so the screen renders deterministically.
void hold_still();

// A screen a provider draws itself. ui gives it one full-screen object (taps, presses and the swipe down on it work
// as on the others) and a timer, and keeps what goes on top: hints, the word pill, the puck's levels, the quick panel,
// the settings (the same drum as over the bot pages, covering it) and the tutorial.
struct Levels;
struct SceneView {
    Face face;        // the conversation's state
    bool sending;     // listening, and your words are still going up
    bool hint;        // a hint or error shows (at CustomScene::hint_y)
    uint32_t now_ms;  // lv_tick_get()
    const Levels* levels;  // the puck's Wi-Fi and battery (set_levels), for a screen that shows them in its own way
    // With CustomScene::disc_r: what the overlays ask of the disc. panel: the quick panel's dial, 0 closed .. 1 open,
    // the disc shrinking to DISC_DIAL as it opens (as a bot's face and the HUD's core do). moving: an overlay moves (a finger, an animation): draw at the
    // frame rate, not as an idle screen.
    float panel;
    bool moving;
    bool buttons;  // the call's buttons show (set_call_buttons): keep the screen under CALL_TOP clear
    // A tap that did nothing (ui::pulse): 0 .. 1 .. 0 over a moment. A scene with a face or a middle swells or
    // lights it by that much, so the tap is seen to have been felt.
    float pulse;
    // A finger down on the screen that may still be a tap: 0 .. 1 as it lands, back to 0 as it lifts or becomes a
    // swipe or a pull. A scene with a face or a middle squeezes it by PRESS_SQUEEZE times this, so the touch shows at
    // once. (moving is set while it changes.)
    float press;
    // The cable's moment (ui::charge), for the scene to apply to its face or middle, as it does the pulse: moved by
    // (jolt_x, jolt_y) px and grown by jolt_grow (times its size) while lightning strikes it, and lit, 0 .. 1, as if
    // from inside: brightened toward white, halfway at 1, only below the line `fill` of the way up it (0 its bottom,
    // 1 its top: all of it). All 0 (fill 1) but during the moment.
    float jolt_x, jolt_y, jolt_grow;
    float lit, fill;
};
constexpr float PRESS_SQUEEZE = 0.03f;
constexpr float DISC_DIAL = 0.2f;  // the middle's size with the quick panel's dial open (of the screen's width)
struct CustomScene {
    void (*draw)(lv_event_t* e);   // the object's LV_EVENT_DRAW_MAIN
    void (*cover)(lv_event_t* e);  // its LV_EVENT_COVER_CHECK (nullptr: LVGL draws what's under it first; see set_covered)
    void (*tick)(lv_obj_t* obj, const SceneView& view);  // every frame_ms while it shows (LVGL task)
    uint32_t frame_ms;
    int hint_y;  // where hints and errors go: the top of their label, and how wide it is
    int hint_w;
    // A screen drawn round a disc in the middle gives its radius with a hint under it, and the core's overlays work
    // round the disc: the quick panel is a dial round it with the volume and brightness arcs; the lessons ring it.
    // The levels are on the pull tab at the top, as on every screen but the HUD. ink: the colour of the overlays'
    // marks over it (rings). disc_r 0: the quick panel is still the dial, fading the screen to black round its X. The
    // settings are the drum over
    // every screen.
    int disc_r = 0;
    uint32_t ink = 0xFFFFFF;
    // The scene stops showing (another assistant's screen takes over): what it holds only to draw may go, and comes
    // back with its next tick. LVGL task. nullptr: it holds nothing worth giving back.
    void (*leave)() = nullptr;
    // Where its face or middle is, for the cable's moment (ui::charge): the lightning lands on a circle of radius
    // avatar_r round (avatar_x, avatar_y), in its colour (accent). avatar_r 0: round the disc (disc_r), else the
    // screen's middle; accent 0: the core's violet.
    int avatar_x = 233, avatar_y = 233, avatar_r = 0;
    // The largest its face gets (ui::avatar_at's r), for where on it an extension puts what it wears (ext::Wear): it
    // is placed once for that size, and keeps that place as the face grows or shrinks. 0: the largest drawn so far.
    int face_r = 0;
    uint32_t accent = 0;
    // A scene on black can restrict sideways swipes to this many rows either side of the screen centre.
    // Include all motion (even the cable's jolt). Zero keeps the full screen for scenes with a backdrop.
    int swipe_half_height = 0;
};
// For a scene's cover check: LVGL draws what is under an object unless the object says it hides that area. An event
// callback can only weaken the base class's answer (lv_event_set_cover_res), so this writes it. Only for an object
// that paints every pixel of the asked area just then.
void set_covered(lv_event_t* e);
// custom: the scene to show for Scene::Custom (kept: it must outlive its use).
void set_scene(Scene s, const CustomScene* custom = nullptr);
Scene scene();

// One page of the home carousel: a bot page (Grok or custom renderer), the Jarvis HUD, or a provider's own scene.
struct PageMember {
    Shape shape = Shape::Circle;
    uint32_t color = 0x777777;
    float tilt = 0;
    std::string photo_id;  // photos::get(photo_id)
};
struct PageSpec {
    Scene scene = Scene::Bots;
    PageStyle style = PageStyle::Grok;
    const ext::PageRenderer* renderer = nullptr;  // Scene::Bots with PageStyle::Custom
    const CustomScene* custom = nullptr;          // Scene::Custom
    std::vector<PageMember> members;              // Scene::Bots (1 = single, 2 = group)
    std::string id;                               // news-dot match key
    std::string name;                             // group label / lower-rim page indicator
    uint32_t color = 0x777777;
};
void build(const std::vector<PageSpec>& pages, int start_page = 0);

// Jarvis mode: a single HUD ring stands in for the bot pages (no swiping, no pill or transcript).
void set_jarvis(bool on);
bool jarvis();
void set_call_open(bool open);  // Jarvis HUD idle label: ONLINE while a voice call is open, else READY

// The call's buttons, while a conversation is on: one pill at the bottom of every home screen, Mute on its left half
// (Action::Mute; amber while the microphone is off) and Hang up on its right (Action::HangUp, red), a gap between
// them. Only Hang up (and the top button) ends a call: a tap anywhere else never does. While the pill shows, the
// screen above CALL_TOP is the scene's and under it the pill's: all of its left half is Mute (the pill's half alone
// is too small a target), on the right Hang up is its painted half and a margin, and the rest does nothing. The
// pill takes no touch for its first 400 ms, so the tap that began the conversation, made twice, doesn't end it. No
// hint shows under a provider's own screen (its place is the pill's). pill false (the setting
// call_buttons off): no pill, only the top button; while muted, a small mic-off badge at the bottom (a tap on it
// unmutes), and the screen above it stays the scene's. Held to hang up, the top button shows a red circle with the
// handset meanwhile, a ring filling round it (set_call_hold), beside the mic-off one if muted.
constexpr int CALL_TOP = 348;
void set_call_buttons(bool on, bool muted, bool pill = true);
void set_call_hold(float p);  // the top button held to hang up: the red half fills, p 0..1; < 0: not held
void set_boot_hold(float p);  // the top button held for setup (0..1 from 600 ms to 5 s; < 0: not held): ring and label

void set_layout(Layout l);
Layout layout();
void set_face(Face f);
// While listening: you stopped talking and what you said is still going up (a weak link), progress 0..1; the face
// shows three dots filling up (Jarvis: SENDING, the outer segments lighting up). Negative: not sending.
void set_sending(float progress);
// The home screen's hint or error line; empty hides it. A size smaller where the round screen hasn't the room for its
// words at the text size, and past the screen's edge even then, cut with an ellipsis.
void set_status(const std::string& text);
// A tap that does nothing (listening, with nothing to send): the face, the HUD's core or a scene's middle pulses once.
void pulse();
// The cable (app.cpp), on the home screen with nothing over it and no conversation (ui/charge.cpp): Plug, the cable
// went in, lightning in the bot's colour strikes its face or middle four times in 0.6 s, lighting it and a little the
// screen, and it shakes; Unplug, it came out, the face dips a little and a spark fizzles out at the bottom; Full, the
// battery is full, light rises through the face from the bottom, then it glows once and settles. Nothing written.
// Bump: no cable, a knock: the screen flashes in its colour and the face lights an instant.
enum class Charge { Plug, Unplug, Full, Bump };
void charge(Charge c);
bool charge_playing();  // the moment is on the screen
// For a scene round a disc: the cable's light over its face (SceneView lit and fill), a white disc of radius r round
// (cx, cy), halfway to white at lit 1, below the line fill of the way up it. Nothing when lit is 0.
void charge_light(lv_layer_t* layer, float cx, float cy, float r, float lit, float fill);
// For a scene, at each of its draws: where its face is now, a circle of radius r round (cx, cy) in screen pixels, for
// what an extension puts on it (ext::Wear); r 0: no face to dress (a picture). charge_light says it too.
void avatar_at(float cx, float cy, float r);
const std::string& status();  // the app's hint or error, as set_status was last told ("": none)
void set_user_text(const std::string& text, bool dim); // convo "You" transcript; empty hides
void pill_show(bool on);
void pill_word(const std::string& word);               // empty clears (ticks stay)

// How each assistant appears on the Assistant page and chooser: plain name, leading gear, or leading cart+.
enum class AssistantState : uint8_t {
    Active,       // paid (or OSS) & configured: switches immediately
    Available,    // paid (or OSS) & not configured: opens setup QR
    Unavailable,  // not paid (paid firmware only): opens setup QR to buy
};

// The assistant chooser: the settings' Assistant page alone (ui/wizard.cpp), title along the bottom: the same drum of
// names, a leading gear on those to set up, a leading cart+ on unpurchased ones, and a state-specific confirmation
// ("Switch to" / "Set up" / "Buy") before acting. A sideways swipe, a finger held still or a minute untouched closes
// it.
void show_assistants(const std::string& title, const std::vector<std::string>& names,
                     const std::vector<AssistantState>& states, int current);
void hide_assistants();

// The quick panel (ui/shade.cpp): what it shows, from the app whenever it changes. A bezel dial round the home
// screen's middle (a bot's face, the Jarvis HUD's core, a provider's disc: CustomScene::disc_r), with volume and
// brightness on the bezel, the battery at the top with the network under it, five buttons, and an X over the middle
// that closes it; in Jarvis mode in the HUD's own parts and lettering. Over a provider's screen without a disc, it
// fades the screen to black round its X.
// The lowest volume and brightness, in percent, wherever they are set: the bottom of a level is never silent or black.
constexpr int LEVEL_MIN = 20;

struct Quick {
    std::string network;          // the Wi-Fi joined; empty: none
    std::string assistant;        // the name of the one in use
    bool switchable = false;      // two or more in the build: a tap opens the chooser (Action::Assistant)
    bool muted = false;           // the microphone is off
    int volume = -1, brightness = -1;  // LEVEL_MIN..100; -1: unavailable, no arc for it
    bool setup = true;            // the setup page's QR can be shown (Action::Setup)
    // The settings lock (doc/settings-lock.md), for guests: only Mute and the levels (no Sleep, Assistant, Setup or
    // Settings), and a Wi-Fi button when guests can change the Wi-Fi (Action::Wifi).
    bool locked = false, wifi = false;
    bool arc_labels = false;      // show Volume and Brightness along the arcs for 3 s on first open
    bool operator==(const Quick&) const = default;
};
void set_quick(const Quick& q);
bool screen_free();  // the home screen is available for input
void close_panel();  // at once (an action that leaves it)

// The settings (ui/wizard.cpp), opened by the quick panel's Settings and by press and hold: a list of them, a vertical
// swipe (or a tap on the upper or lower third) to choose one and a tap to open its page, where the same choose its
// value, which applies when it is set (on_setting). A sideways swipe, either way, goes back: from a page to the list,
// from the list out of the settings. They look the same with every assistant and mode: a drum over black, as over the
// bot pages. What they show comes from the app whenever it may have changed, as set_quick.
struct SettingsView {
    std::vector<Setting> pages;  // the settings there are, in the list's order (one alone: its page, without a list)
    int volume = 0, brightness = 0, speed = 100;  // LEVEL_MIN..100; speed in hundredths (70..150)
    int text_size = 1;           // 0 Smaller, 1 Normal, 2 Larger
    std::vector<std::string> assistants, voices, sleep;  // the lists' choices, as shown
    std::vector<AssistantState> assistants_state;        // Active: plain; Available: gear; Unavailable: cart+
    std::string extra_title, extra_button, extra_subtitle;  // Setting::Extra page labels
    // Setting::About's lines: the build's name ("Open Puk"), its version ("Version 1.4.2"), its commit and the day it
    // was built ("bb11393 · 2026-12-09"), and an optional device-identity line from ext::about_device().
    std::string about[4];
    int assistant = 0, voice = 0, sleep_at = 0;          // the one chosen in each
    bool words = false, interrupt = false, sounds = true;
    // Setting::Toggle1..3: an extension's own on/off settings (ext::toggles), those with a title.
    struct Toggle {
        std::string title;
        ToggleIcon icon = ToggleIcon::Spark;
        bool on = false;
        bool operator==(const Toggle&) const = default;
    };
    Toggle toggles[3];
    std::string network;  // the Wi-Fi joined; empty: none
    std::vector<std::string> networks;  // the known ones in range, the one joined among them: the Wi-Fi page's list
    bool operator==(const SettingsView&) const = default;
};
void set_settings(const SettingsView& v);
void set_text_size(int size);  // 0 Smaller (24 px), 1 Normal (30 px), 2 Larger (32 px); redraws at once
// Opens them on their list; first: the first time ever, a ghost finger shows its roll and its tap once.
void show_settings(bool first);
// Leaves them for the home screen; false when they weren't open. A sideways swipe on the list (or the top button's
// short press: back()), a minute without a touch and the screen dimming (dimmed()) leave them too.
bool close_settings();
bool settings_shown();

// The top button's short press, for what is over the home screen: one step back, or closed when there is nowhere to
// go back to. In the settings, as a sideways swipe: a page to their list (a question on it answered No), the list or
// a page alone out. Else the tutorial: its lessons skipped to their end, a moment or the end closed. Else
// the quick panel closed. False when none of them showed: the button is the app's (mute, standby).
bool back();

// The first minutes (ui/tutorial.cpp), each once: the app says when (Settings::seen). Both return false, showing
// nothing, while the screen has something else up (the quick panel, the settings, the assistant chooser, a notice,
// the tutorial itself); the app tries again later.
// The first bot (or assistant) arrived after the sign-in: it lands, the others at the edges, then the lessons, each
// waiting for its gesture (tap, swipe sideways with two bots or more, swipe down, hold, then BOOT, the Back/Sleep
// button, over the settings the hold opened; Jarvis and a provider's own screen: no swipe sideways). The gestures do
// the tutorial's, not the app's: a tap starts no conversation. Skip, or BOOT's short press (back()), ends
// them; the end says where to see them again (Setting::Tutorial). on_tutorial when it ends. A notice over them pauses
// them.
bool start_tutorial(const std::string& assistant);
// The same lessons again, from the settings' Tutorial page: the settings close and the lessons play as the first time.
// assistant "" (in a conversation, or the screen has something else up): the settings close, and nothing more.
void replay_tutorial(const std::string& assistant);

// The puck's own state, which every home screen shows in its way (ui/status.cpp): the app tells it whenever it
// changes. Normal mode: a pull tab at the top edge; Jarvis: the HUD's words, segments and orange arc; a provider's
// own screen: the pull tab, and SceneView::levels for its own way.
enum class Wifi { None, Weak, Fair, Good, Connecting, Lost };  // None: no Wi-Fi to show (setup mode)
struct Levels {
    Wifi wifi = Wifi::None;
    int battery = -1;  // percent; -1: no battery (on USB power alone)
    bool charging = false;
    bool battery_low() const { return battery >= 0 && !charging && battery <= 15; }  // the low-battery colours
    bool operator==(const Levels&) const = default;
};
void set_levels(const Levels& l);
// The screen came back on (from dim, off or light sleep): the levels show for a moment, big, unless a conversation
// is on, or glance is false (an extension woke it: app::wake_quietly).
void woke(bool glance = true);
// The screen dimmed or went off (standby, sleep): the quick panel and the settings close, and until woke() a touch
// on a home screen only wakes the puck (the app's on_tap), whatever it goes on to be: no swipe down opens the panel
// and no swipe sideways turns the page.
void dimmed();
// The way into standby, the one only the button ends: a card that says so ("Standby", "Press Back/Sleep to wake")
// over everything, until woke() or show_standby(false).
void show_standby(bool on);

// True while the quick panel, settings, assistant chooser or tutorial is over the home screen.
bool overlay_shown();
// A bot spoke up on its own while an overlay was open: show a small "Tap to stop" pill over the overlay so the
// reply can play out (or be stopped) without losing the user's place.
void set_reply_stop(bool on);

// Full-screen message (setup mode, missing key, errors). qr may be empty. reveal (if any) replaces body only while
// the screen is held down.
// While the screen lock shows, a notice waits under it, unless over_lock (a firmware update's, which asks nothing).
// A QR fills the screen and says nothing of how to leave it: a line under it does, hint, or "Tap to close" without
// one (a tap closes those). Its words are as big as the text size asks, or a size smaller where the round screen
// hasn't the room for them (a QR leaves little above and under it).
void show_notice(const std::string& title, const std::string& body, const std::string& qr, const std::string& reveal = "",
                 bool over_lock = false, const std::string& hint = "");
void hide_notice();
bool notice_visible();
// A question: a notice with a line to read under its title (a name, a code to compare) and two buttons, No and Yes,
// as the settings' "Switch to ...?". A tap on one goes to on_answer; a tap anywhere else does nothing, so it stays
// until it is answered or hide_notice().
void show_question(const std::string& title, const std::string& body);

// A path of steps the puck follows while it is walked elsewhere (a page, a cable): a ring of `total` segments round
// the screen, the ones before `current` done (mint), `current` breathing (violet), the rest dim; in the middle
// "<current> of <total>", the step's name, and a label under it. It is a notice (notice_visible, hide_notice, a tap
// goes to on_tap), and only its breathing segment is drawn again as it breathes. still: it doesn't breathe (a screen
// that is about to stop drawing, and stays as it is). wifi: the Wi-Fi symbol over the count, for a step that joins a
// network: dim (None), its fan filling up again and again (Connecting), lit in green as far as the signal goes (Weak,
// Fair, Good), or struck through (Lost). progress: 0 to 100, the current segment lit that far from its start, for
// a step that says how far it is (it doesn't breathe then); showing the same steps with another progress draws that
// segment alone again. A path of one step (total 1) is a ring of its own: "42%" in the count's place.
struct Steps {
    int current = 0, total = 0;
    std::string name, label;
    bool still = false;
    std::optional<Wifi> wifi;
    int progress = -1;
    bool operator==(const Steps&) const = default;
};
void show_steps(const Steps& s);

// A board without a screen (board::HAS_SCREEN false) shows the puk's state on its LED ring instead (ring.h), from what
// the calls above say and these, which no screen object says. Nothing on a board with a screen.
void set_ring_dot(ring::Dot d);         // the dot when nothing else shows: ready, or the standing trouble
void ring_blink(ring::Blink b);         // two blinks now: Ok (done: Wi-Fi joined, a sign-in linked), Refused (an error)
void set_ring_connecting(bool on);      // the call is being connected: a blue dot runs
// A demo: the ring shows this state (copied; its steps, if any, must outlive it) whatever the puk does; nullptr gives
// the ring back.
void ring_force(const ring::State* s);
// The same with the LEDs' colours themselves, leds[board::LED_COUNT] as board::set_leds takes them (copied), for a
// test that lights one LED; nullptr gives the ring back.
void ring_force_leds(const uint32_t* leds);

// The screen lock (ui/lockscreen.cpp; doc/screen-lock.md): the PIN's keypad over everything, the notices too (but
// over_lock's). The last digit goes to on_pin; the app checks it, then hides it or says it was wrong. wait_ms: tries
// on hold this long (a countdown instead of the dots). label: under the dots before the first digit ("Enter PIN" when
// empty; a line break makes a second, dimmer line). digits: the PIN's length (the settings lock's is 8). owner_key:
// an Owner key under the label, which switches the keypad to the settings lock's 8 digits ("Settings PIN"; both locks
// on, doc/settings-lock.md). The quick panel, the settings, the chooser and the tutorial go when it shows.
void show_lock(uint32_t wait_ms = 0, const std::string& label = "", int digits = 4, bool owner_key = false);
void hide_lock();
bool lock_shown();
void lock_wrong(uint32_t wait_ms);  // the dots shake and clear; wait_ms > 0: and tries are on hold

}  // namespace ui
