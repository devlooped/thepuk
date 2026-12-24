#pragma once
// The LED ring of a board without a screen: what the puk is doing, as one frame of LED colours. One language for
// every state (doc/usage.md, "Without a screen"): colour is the subject (blue the conversation, red stop, amber the
// network, violet the puk itself, green your voice or done), motion is whose turn it is (breathing: it waits for you; a dot running:
// wait for it; an arc growing: progress, one running out: ending; two blinks: a result; steady: until you change it).
// "The dot" is the LED nearest the button; arcs start there.

#include <stdint.h>

#include "ui.h"

namespace ring {

// What a notice over everything is, for its look: none; one that asks something of the person, or a question
// (dotted violet breathing: set me up); the puk busy with itself, a firmware update's (two violet dots running).
enum class Notice : uint8_t { None, Setup, Busy, Question, Page };
// The dot, when nothing else shows: ready (dim white), no Wi-Fi (blinking amber), the assistant not set up or a
// sign-in needed (breathing violet), stopped after a crash (blinking red).
enum class Dot : uint8_t { Ready, NoWifi, NeedsSetup, Fault };
// Two blinks of the whole ring, a moment's result: Ok green (done), Refused red (that didn't work).
enum class Blink : uint8_t { None, Ok, Refused };

// A syllable can survive echo suppression for just one mic frame. Keep it visible
// across several refreshes, but clear it immediately when capture stops.
struct MicPulse {
    uint32_t last = 0;
    float held = 0;
    float update(float level, uint32_t now);
};

struct State {
    // The conversation: its face, a conversation on, the call being connected, the mic off.
    ui::Face face = ui::Face::Idle;
    bool call = false, connecting = false, muted = false;
    float send = -1;  // sending what you said, 0..1; -1: not
    float mic = -1;   // your voice's level, 0..1; -1: the mic isn't captured
    float out = 0;    // the bot's voice's level, 0..1
    uint32_t ended_at = 0;  // when the last conversation ended (now_ms's clock): the ring fades to the dot; 0: none
    // The button held: to hang up, or for setup, 0..1; -1: not held.
    float hang_hold = -1, setup_hold = -1;
    // The puk itself: starting; a notice; the steps it follows (a notice too; nullptr: none).
    bool starting = false;
    Notice notice = Notice::None;
    const ui::Steps* steps = nullptr;
    ui::Wifi wifi = ui::Wifi::None;  // the network (ui::Levels::wifi)
    Dot dot = Dot::Ready;
    Blink blink = Blink::None;
    uint32_t blink_at = 0;  // when the blink started (now_ms's clock)
};

// The frame at now_ms: leds[count], 0x00RRGGBB each, the first one by the button, clockwise, at full brightness (the
// board scales it). When several looks apply, the first of these wins: the button held, a blink, the puk busy
// (starting, updating), the conversation (mic off over its other looks), setup, the network, the dot. Nothing but its
// arguments decides the frame.
void frame(const State& s, uint32_t now_ms, uint32_t* leds, int count);

}  // namespace ring
