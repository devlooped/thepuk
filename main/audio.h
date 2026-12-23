#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Mono PCM16 @ 24 kHz in both directions.
namespace audio {

constexpr int RATE = 24000;

using MicSink = void (*)(const int16_t* pcm, size_t samples, void* ctx);

esp_err_t start(int volume);
void set_volume(int volume);  // 0..100
int volume();

void set_mic_sink(MicSink sink, void* ctx);
void set_capture(bool on);   // forward mic frames to the sink
bool capturing();
float mic_level();            // 0..1, smoothed: of what is captured (nothing while capture is off: muted)
#ifdef CONFIG_THEPUK_BOARD_RESPEAKER_XVF3800
float pending_mic_rms();  // PCM16 RMS of the confirmed mic frame still in the echo buffer, or zero
#endif
// Talk-over: the mic comes with the puck's own voice taken out of it (an echo canceller), so it can stay open while
// the bot speaks and talking over the bot interrupts it, as in the Grok Bot app (voicecall.h). False where there is
// no echo canceller: the mic then closes while the bot talks, and a tap interrupts.
bool duplex();
void set_talk_over(bool on);  // the setting: off, the mic closes while the bot talks even with an echo canceller
// The mic sensitivity setting (0..42 dB). With talk-over on the puck part of it is applied after the echo canceller
// instead of at the mic (audio.cpp DUCK_DB), so the puck's own voice doesn't clip the mic.
void set_mic_gain(int db);

// Speaker queue. Writer: network task. Reader: speaker task.
size_t play(const int16_t* pcm, size_t samples, int timeout_ms);
// Briefly stop consuming the queue during talk-over while capture and I2S continue.
// A confirmed interruption flushes it. Otherwise playback resumes at the same sample.
void hold_playback(int ms);
bool playback_held();
void flush();                 // drop everything queued
bool playing();               // queued or in-flight audio
uint32_t written();           // total samples ever queued
uint32_t played();            // total samples consumed (flushed samples count as consumed)
float out_level();            // 0..1, smoothed

// Standby (light sleep or idle while awake): the speaker and mic tasks park and the chips go off (board::audio_power),
// so I2S and codecs draw nothing when silent. play(), earcon(), set_capture(true), and resume() turn them back on.
bool pause();
void resume();
bool paused();
void idle_tick();  // call periodically when idle to pause codecs after a short quiet window

// Short UI sounds (generated tones), mixed into the speaker queue at the set volume: a conversation's Start (rising)
// and End (falling), an Error (two low notes), and a Tick (a key typed, the microphone turned off or on). The cable's
// (ui::charge): Plug, a crackle and two bright notes a fifth apart (B5, F#6); Unplug, the two falling; Full, three
// rising (B5, F#6, B6). The mic hears nothing while one plays (it would take it for speech), so the app plays them
// only where nobody talks.
enum class Earcon { Start, End, Error, Tick, Plug, Unplug, Full };
void earcon(Earcon e);
// A tune of its own, played as an earcon is (at most 450 ms of it): each note from f0 to f1 Hz over ms, then gap ms of
// silence. Lin rises over its first tenth and falls to the end; Bell rises in 4% and dies away; Click dies away at
// once; Crackle is noise that dies away; Soft swells and fades, as a hum. gain: of an earcon's loudness.
enum class Env : uint8_t { Lin, Bell, Click, Crackle, Soft };
struct Note {
    float f0, f1;
    int ms, gap;
    Env env;
};
void tune(const Note* notes, int n, float gain = 1);
uint32_t earcons();  // how many have played since the start (the simulator's UI scripts count them)

}  // namespace audio
