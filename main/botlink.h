#pragma once

// Voice turns with the user's own assistants (their memory, tools and context), through the active provider
// (provider.h). Two paths:
//   voice call (default): the provider's voice session. Grok Bot's: speech-to-speech on xAI's realtime API, like
//     the Grok Bot app's calls (voicecall.h);
//   classic (fallback when the call can't be set up, for providers that have one: Grok Bot with an xAI key):
//     on-device VAD capture -> xAI speech-to-text -> Grok Bot turn -> xAI text-to-speech in the bot's own voice.
//     The Grok Bot transcript watch is opened as soon as listening starts, so its slow server-side setup overlaps
//     with the user speaking.

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "bots.h"

namespace botlink {

struct Event {
    enum Type {
        Heard,      // speech detected
        SpeechEnd,  // end of speech detected; capture stopped, transcribing
        UserText,   // text: what the user said
        Activity,   // text: short status while the bot works ("" = none)
        SayStart,   // text: words of one spoken segment; start: audio::written() before its first sample
        SayDone,    // samples: length of the segment that last started
        Done,       // the bot's turn is over and all its speech is queued
        Bye,        // the bot ended the call (it said goodbye): after this turn, don't listen for a follow-up
        Error,      // text: short user-facing message; auth: the active provider's sign-in expired
        Incoming,   // text: agent id. The bot started talking on its own (a voice-call update): a new turn the
                    // app adopts, or cancels if it is still current and the app can't show it
        Interrupted,  // voice call with talk-over (audio::duplex()): the person talked over the bot. Its reply is
                      // dropped; stop the speaker. The turn carries on, listening to them (already heard)
        SpeechDiscarded,  // no usable speech after all: listen again on this turn, without cancelling the call
    } type;
    uint32_t turn = 0;
    std::string text;
    uint32_t start = 0, samples = 0;
    bool auth = false;
};
using Handler = void (*)(Event* ev);  // takes ownership; called from botlink and mic tasks

void init(Handler h);

// Starts listening for a turn with a remote bot (bot.remote_id must be set), on the active provider. Returns the
// turn id carried by events; anything from an older turn should be ignored.
uint32_t start(const Bot& bot);
void feed(const int16_t* pcm, size_t samples);  // mic frames (from the mic task)
void commit();                                   // user tapped: stop listening and send what was heard
void cancel();                                   // abandon the current turn and drop its pending speech
uint32_t current();                              // current turn id (0 = none)
bool voice_call();                               // the current turn runs on the voice call (not the classic path)
bool call_open();                                // a voice call is connected, even between turns
float send_progress();  // voice call: you stopped talking and 0..1 of it has gone up; -1 otherwise (provider.h)
bool call_ready();                               // and set up: the mic reaches the server
void hang_up();                                  // close the voice call now (sleep)
// A call's check: whether a call with a bot can be set up now, without a conversation. check_begin() opens the active
// provider's voice session as a turn would, with the mic closed, and returns the check's id; 0 with *err (short) when
// a turn or another check is on, or the provider can't call. check_state() follows it. check_end() hangs up, unless a
// turn took the call over meanwhile (start(): the check gives way to it). The check's events never reach the handler.
// check_begin() and check_end() on the task that starts the turns; check_state() on any.
enum class Check {
    Pending,  // the call is being set up
    Ready,    // it is set up: the mic would reach the server
    Failed,   // it couldn't be (*err; *auth: the provider's sign-in no longer works)
    Gone,     // not this check any more: a turn started, the call was hung up, or it was ended
};
uint32_t check_begin(const Bot& bot, std::string* err);
Check check_state(uint32_t id, std::string* err = nullptr, bool* auth = nullptr);
void check_end(uint32_t id);
std::vector<std::string> news();                 // bots with a task answer waiting
bool work_pending();                             // a task or an owed answer still on its way
void set_viewing(const std::string& agent_id);   // the bot whose page is shown

// Text cleanup for speech and the word pill: drops markdown, URLs and emoji.
std::string speakable(const std::string& text);

}  // namespace botlink
