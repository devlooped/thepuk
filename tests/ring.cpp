// Build with main/ui/ring.cpp and -Imain on a C++20 host.
#include "ui/ring.h"
#include <cassert>

int main() {
    ring::State s;
    ring::MicPulse pulse;
    s.call = true;
    s.face = ui::Face::Speak;
    s.out = 0.8f;
    uint32_t leds[12];
    auto voices = [&](bool speaking, bool hearing) {
        ring::frame(s, 1000, leds, 12);
        for (int i = 0; i < 12; ++i) {
            const auto c = leds[i];
            const auto r = c >> 16, g = (c >> 8) & 255, b = c & 255;
            if (i % 2 == 0 && speaking) assert(b > g && b > r);
            else if (i % 2 && hearing) assert(g > b && g > r);
            else assert(!c);
        }
    };

    // Count LED 1 at the button. An interruption leaves the caller's six
    // lights on as the other six go out.
    s.mic = pulse.update(0.1f, 0);
    voices(true, false);
    s.mic = pulse.update(0.55f, 100);
    voices(true, true);
    s.face = ui::Face::Listen;
    s.mic = pulse.update(0, 319);
    voices(false, true);
    assert(pulse.update(0, 320) == 0);

    // Mute clears even a just-started pulse. No green on reopening.
    pulse.update(0.8f, 330);
    s.mic = pulse.update(-1, 340);
    s.muted = true;
    ring::frame(s, 340, leds, 12);
    for (auto c : leds) assert((c >> 16) > ((c >> 8) & 255) && (c >> 16) > (c & 255));
    s.muted = false;
    s.face = ui::Face::Speak;
    s.mic = pulse.update(0, 350);
    voices(true, false);

    s = {};
    s.setup_hold = 0.5f;
    ring::frame(s, 500, leds, 12);
    for (int i = 0; i < 12; ++i) assert(bool(leds[i]) == (i < 6));
    s.setup_hold = -1;
    s.notice = ring::Notice::Page;
    ring::frame(s, 1000, leds, 12);
    for (auto c : leds) assert((c & 255) > (c >> 16) && (c >> 16) > ((c >> 8) & 255));
    ring::frame(s, 1500, leds, 12);
    for (auto c : leds) assert(!c);
}
