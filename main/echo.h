#pragma once

// The puck's own voice taken out of the mic, so the mic can stay open while the bot speaks and talking over the bot
// interrupts it (audio::duplex(), voicecall.h), the way the Grok Bot app relies on the system's echo canceller.
//
// The speaker sits a few cm from the mics: the bot's voice reaches them ~20 dB louder than a person at arm's length
// (and at the +30 dB default mic gain it clips the converter, after which nothing can take it out: audio.cpp turns
// the gain down for that). Espressif's full-duplex echo canceller (esp-sr) predicts the echo from the speaker
// reference the ES7210 records alongside the mic (board.h MIC_SLOTS) and removes it, then suppresses what is left.
// It runs at 16 kHz in 32 ms frames; this wraps it for the puck's 24 kHz audio.
//
// It takes ~20 dB out, and the server's VAD now and then took what was left for the person: the bot interrupted
// itself. So while the speaker plays, the mic is passed on only while someone talks over it, which shows in how
// much less the canceller then takes out (their voice isn't echo); otherwise silence goes on. And until it has
// locked on (the first second or so of the bot's first reply after a restart, or after the mic gain changed)
// nothing is passed on while the speaker plays. If it never locks on, the mic just stays silent while the bot
// speaks, and a tap interrupts as without talk-over.
//
// Uses the board's ES7210 hardware speaker reference channel.

#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace echo {

bool init();  // false: no canceller (out of memory); no talk-over then

// One stretch of mic audio (24 kHz) with the speaker reference recorded alongside it. Appends what comes out to
// *out: the mic with the echo removed, times `gain` (saturating), at 24 kHz. It works in whole frames, so a call
// appends nothing, one frame or two (768 samples each).
void process(const int16_t* mic, const int16_t* ref, size_t n, float gain, std::vector<int16_t>* out);

// The echo path changed (mic or reference gain): lock on again before anything is let through.
void reset();

// For a while without the canceller, to lend its internal RAM (~12 KB) to something that can only use that (a
// radio's controller): process() passes the mic on as it is (times gain), and audio has no talk-over meanwhile.
// resume() makes it again (and locks on again). Any task.
void pause();
void resume();
bool paused();
bool locked();        // it is taking the echo out (see above)
float taken_out_db();  // how much of the echo it removes, smoothed (0 before it has measured any)

}  // namespace echo
