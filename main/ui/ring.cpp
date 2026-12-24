// The LED ring's language (ring.h): one look for each state, from one table of colours, levels and timings.
#include "ring.h"

#include <algorithm>
#include <cmath>

namespace {

// The palette: one colour a subject, tuned for WS2812 LEDs (their green outshines their red, so amber leans red of a
// screen's amber, and violet leans blue). The board scales them by the brightness setting.
constexpr uint32_t BLUE = 0x1E6CFF;    // the conversation
constexpr uint32_t RED = 0xFF0A00;     // stop: mic off, hanging up, that didn't work, a fault
constexpr uint32_t AMBER = 0xFF7800;   // the network
constexpr uint32_t VIOLET = 0x8C28FF;  // the puk itself: starting, setup, updating
constexpr uint32_t GREEN = 0x14FF3C;   // your voice, or two blinks for done
constexpr uint32_t WHITE = 0xFFFFFF;   // the dot, ready

// Levels, 0..1 of a colour.
constexpr float DOT_READY = 0.30f, DOT_LIT = 0.80f;
constexpr float HOLD = 0.90f;                      // the button held: the arc
constexpr float MUTED = 0.45f;                     // mic off: steady, dim
constexpr float BLINK = 0.90f;
constexpr float LISTEN_LO = 0.18f, LISTEN_HI = 0.60f;
constexpr float MIC_FROM = 0.20f;  // ignore room noise below about -44 dBFS
constexpr float VOICE_LO = 0.15f;
constexpr float RUN = 0.90f, TAIL = 2.5f;           // a dot running, and its tail, in LEDs
constexpr float SEND = 0.80f;
constexpr float SETUP_LO = 0.12f, SETUP_HI = 0.70f;
constexpr float STEP_DONE = 0.60f, TRACK = 0.08f;  // a step done; what's still to go of an arc with progress
constexpr float FAN = 0.80f;
constexpr float FADE_FROM = 0.40f;                 // a conversation's ring, as it starts to fade

// Timings, ms.
constexpr uint32_t LISTEN_BREATH_MS = 2800, SETUP_BREATH_MS = 2400;
constexpr uint32_t TURN_MS = 1100;       // the conversation's dot, one turn
constexpr uint32_t BUSY_TURN_MS = 1600;  // the puk's two dots, one turn
constexpr uint32_t BLINK_ON_MS = 160, BLINK_OFF_MS = 140, BLINK_MS = 600;  // two blinks, then a pause
constexpr uint32_t FAN_GROW_MS = 1100, FAN_MS = 1500;  // the Wi-Fi's fan grows, holds, and starts again
constexpr uint32_t NO_WIFI_MS = 2000, NO_WIFI_ON_MS = 600;
constexpr uint32_t FAULT_MS = 1000, FAULT_ON_MS = 500;
constexpr uint32_t FADE_MS = 700;        // a conversation's end, the ring to the dot

constexpr float TWO_PI = 6.2831853f;

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

uint32_t scale(uint32_t c, float k) {
    k = clamp01(k);
    const uint32_t r = (uint32_t)lroundf(((c >> 16) & 0xFF) * k), g = (uint32_t)lroundf(((c >> 8) & 0xFF) * k),
                   b = (uint32_t)lroundf((c & 0xFF) * k);
    return (r << 16) | (g << 8) | b;
}

uint32_t mix(uint32_t a, uint32_t b, float t) {
    t = clamp01(t);
    auto ch = [t](uint32_t x, uint32_t y) { return (uint32_t)lroundf((float)x + ((float)y - (float)x) * t); };
    return (ch((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16) | (ch((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8) |
           ch(a & 0xFF, b & 0xFF);
}

// 0..1..0 over period_ms, from lo to hi.
float breathe(uint32_t now, uint32_t period_ms, float lo, float hi) {
    const float t = (float)(now % period_ms) / (float)period_ms;
    return lo + (hi - lo) * (0.5f - 0.5f * std::cos(t * TWO_PI));
}

void fill(uint32_t* leds, int n, uint32_t c) { std::fill_n(leds, n, c); }

// An arc from the dot, clockwise, p of the ring (0..1), its leading LED lit as far as it has got.
void grow(uint32_t* leds, int n, float p, uint32_t lit, uint32_t rest) {
    const float head = clamp01(p) * n;
    for (int i = 0; i < n; i++) leds[i] = mix(rest, lit, head - i);
}

// How lit LED i is by a dot at head (in LEDs round the ring), its tail behind it, the LED ahead lighting as it comes.
float dot_at(float head, int i, int n) {
    float d = std::fmod(head - (float)i, (float)n);
    if (d < 0) d += n;
    if (d > n - 1) return d - (n - 1);
    return d < TAIL ? 1 - d / TAIL : 0;
}

// dots dots evenly round the ring, one turn in turn_ms, from the dot.
void run(uint32_t* leds, int n, uint32_t now, uint32_t turn_ms, int dots, uint32_t c) {
    const float head = (float)(now % turn_ms) / (float)turn_ms * n;
    for (int i = 0; i < n; i++) {
        float k = 0;
        for (int d = 0; d < dots; d++) k = std::max(k, dot_at(head + (float)n * d / dots, i, n));
        leds[i] = scale(c, RUN * k);
    }
}

bool blinking(const ring::State& s, uint32_t now) {
    return s.blink != ring::Blink::None && now - s.blink_at < BLINK_MS;
}

// Busy with itself: starting, a firmware update's notice, or a path of one step that says how far it is.
bool busy(const ring::State& s) {
    return s.starting || s.notice == ring::Notice::Busy ||
           (s.steps && s.steps->total <= 1 && s.steps->progress >= 0);
}

bool in_conversation(const ring::State& s) { return s.call || s.connecting || s.face != ui::Face::Idle; }

void conversation(const ring::State& s, uint32_t now, uint32_t* leds, int n) {
    if (s.muted) return fill(leds, n, scale(RED, MUTED));
    // The mic already captures the first question during connection and stays open during upload.
    const bool speaking = s.face == ui::Face::Speak;
    const bool hearing = s.mic > MIC_FROM;
    if (speaking || hearing) {
        // Count from the button as LED 1. Both voices can be present until the bot stops.
        const uint32_t bot = speaking ? scale(BLUE, VOICE_LO + (1 - VOICE_LO) * clamp01(s.out * 1.4f)) : 0;
        const uint32_t you = hearing ? scale(GREEN, 0.50f + (s.mic - MIC_FROM)) : 0;
        for (int i = 0; i < n; i++) leds[i] = i % 2 ? you : bot;
        return;
    }
    if (s.connecting || s.face == ui::Face::Think) return run(leds, n, now, TURN_MS, 1, BLUE);
    if (s.face == ui::Face::Listen && s.send >= 0) return grow(leds, n, s.send, scale(BLUE, SEND), 0);
    fill(leds, n, scale(BLUE, breathe(now, LISTEN_BREATH_MS, LISTEN_LO, LISTEN_HI)));
}

// The ring in as many segments as steps: done green, the current one violet (amber when its network fails),
// breathing or lit as far as it is, the rest dark. A gap after each segment of three LEDs or more.
void steps(const ui::Steps& st, uint32_t now, uint32_t* leds, int n) {
    const int total = std::max(1, st.total);
    for (int k = 0; k < total; k++) {
        const int i0 = k * n / total, i1 = (k + 1) * n / total;
        const int end = total > 1 && i1 - i0 >= 3 ? i1 - 1 : i1;
        const int step = k + 1;
        if (step < st.current) {
            for (int i = i0; i < end; i++) leds[i] = scale(GREEN, STEP_DONE);
        } else if (step == st.current) {
            const uint32_t c = st.wifi && *st.wifi == ui::Wifi::Lost ? AMBER : VIOLET;
            if (st.progress >= 0) {
                grow(leds + i0, end - i0, std::min(st.progress, 100) / 100.0f, scale(c, SETUP_HI), scale(c, TRACK));
            } else {
                const float lvl = st.still ? SETUP_HI : breathe(now, SETUP_BREATH_MS, SETUP_LO, SETUP_HI);
                for (int i = i0; i < end; i++) leds[i] = scale(c, lvl);
            }
        }
    }
}

// What shows with no conversation: setup, the network, the dot.
void calm(const ring::State& s, uint32_t now, uint32_t* leds, int n) {
    if (s.steps) return steps(*s.steps, now, leds, n);
    if (s.notice == ring::Notice::Setup || s.notice == ring::Notice::Question) {  // every other LED: set me up
        const uint32_t c = scale(VIOLET, breathe(now, SETUP_BREATH_MS, SETUP_LO, SETUP_HI));
        for (int i = 0; i < n; i += 2) leds[i] = c;
        return;
    }
    if (s.wifi == ui::Wifi::Connecting) {  // the fan: from the dot to both sides, again and again
        const uint32_t t = now % FAN_MS;
        const float half = std::min(1.0f, (float)t / FAN_GROW_MS) * (n / 2.0f);
        for (int i = 0; i < n; i++) leds[i] = scale(AMBER, FAN * clamp01(half + 1 - (float)std::min(i, n - i)));
        return;
    }
    if (s.dot == ring::Dot::Fault) {
        leds[0] = now % FAULT_MS < FAULT_ON_MS ? scale(RED, DOT_LIT) : 0;
    } else if (s.dot == ring::Dot::NoWifi || s.wifi == ui::Wifi::Lost) {
        leds[0] = now % NO_WIFI_MS < NO_WIFI_ON_MS ? scale(AMBER, DOT_LIT) : 0;
    } else if (s.dot == ring::Dot::NeedsSetup) {
        leds[0] = scale(VIOLET, breathe(now, SETUP_BREATH_MS, 0.25f, DOT_LIT));
    } else {
        leds[0] = scale(WHITE, DOT_READY);
    }
}

}  // namespace

namespace ring {

float MicPulse::update(float level, uint32_t now) {
    if (level > MIC_FROM) {
        held = level;
        last = now;
    } else if (level < 0 || now - last >= 220) {
        held = 0;
    }
    return held > 0 ? held : level;
}

void frame(const State& s, uint32_t now, uint32_t* leds, int n) {
    if (!leds || n <= 0) return;
    fill(leds, n, 0);
    if (s.hang_hold >= 0) {  // a full red ring running out clockwise from the dot
        const float gone = clamp01(s.hang_hold) * n;
        for (int i = 0; i < n; i++) leds[i] = scale(RED, HOLD * clamp01(i + 1 - gone));
        return;
    }
    if (s.setup_hold >= 0) return grow(leds, n, s.setup_hold, scale(VIOLET, HOLD), 0);
    if (blinking(s, now)) {
        const uint32_t t = now - s.blink_at;
        const bool on = t < BLINK_ON_MS || (t >= BLINK_ON_MS + BLINK_OFF_MS && t < 2 * BLINK_ON_MS + BLINK_OFF_MS);
        if (on) fill(leds, n, scale(s.blink == Blink::Ok ? GREEN : RED, BLINK));
        return;
    }
    if (busy(s)) {
        if (s.steps && s.steps->progress >= 0 && !s.starting && s.notice != Notice::Busy)
            return grow(leds, n, std::min(s.steps->progress, 100) / 100.0f, scale(VIOLET, SETUP_HI),
                        scale(VIOLET, TRACK));
        return run(leds, n, now, BUSY_TURN_MS, 2, VIOLET);
    }
    if (s.notice == Notice::Page) {
        if (now % 1000 < 500) fill(leds, n, scale(VIOLET, SETUP_HI));
        return;
    }
    if (in_conversation(s)) return conversation(s, now, leds, n);
    calm(s, now, leds, n);
    if (s.ended_at && now - s.ended_at < FADE_MS) {  // the conversation's ring fades to what shows now
        const float left = 1 - (float)(now - s.ended_at) / FADE_MS;
        const uint32_t from = scale(BLUE, FADE_FROM);
        for (int i = 0; i < n; i++) leds[i] = mix(leds[i], from, left);
    }
}

}  // namespace ring
