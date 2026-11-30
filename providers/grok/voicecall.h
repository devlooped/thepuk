#pragma once

// Speech-to-speech turns over xAI's realtime API, the way the Grok Bot app's voice calls work:
//   GrokBotService/MintSandVoiceCallSecret  -> short-lived client secret + realtime websocket URL
//   GrokBotService/VoiceCallHarnessSession  -> the call's instructions and tools for this bot
//   wss://api.x.ai/v1/realtime              -> mic PCM in, the bot's voice out, server-side VAD
//   tool calls                              -> GrokBotService/VoiceCallHarnessTool; send_task goes to the bot
//                                              itself and its reply comes back as an async update
// One call stays open across turns (and closes after a while idle). Used by botlink; events use botlink's types.
// Half-duplex without an echo canceller: the call's mic closes while the bot talks, so the bot never hears itself,
// and a tap while it talks becomes a cancel() plus a new turn.
// Talk-over with one (audio::duplex()), as the Grok Bot app's calls: the mic keeps going up while the bot thinks and
// speaks, and when the server's VAD hears the person (input_audio_buffer.speech_started) the bot is interrupted:
// botlink::Event::Interrupted stops the speaker, the rest of that reply is dropped, the server is told how much of it
// was heard (conversation.item.truncate), and the same turn listens on. A tap still works as above.

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "bots.h"

namespace voicecall {

struct Hooks {
    // Posts a botlink::Event (type is botlink::Event::Type).
    void (*post)(int type, uint32_t turn, const std::string& text, uint32_t start, uint32_t samples, bool auth);
    uint32_t (*current)();                  // botlink's live turn (0 = none)
    // Opens a new turn for speech the bot (agent id) starts on its own (0 = refused).
    uint32_t (*adopt)(const std::string& agent);
    void (*fallback)(uint32_t turn);        // the call could not be set up: run this turn the classic way
};

void init(const Hooks& h);
bool usable();  // linked to Grok Bot and the realtime path has not failed recently
void set_disabled(bool off);  // tests: force the classic path
bool call_open();             // a call is connected (it stays open between turns, then hangs up when idle)
bool call_ready();            // and its session is set up: what the mic hears reaches the server from here on

void start(uint32_t turn, const Bot& bot);  // listen for a turn (connects the call if needed)
void feed(const int16_t* pcm, size_t samples);
// The puck heard you stop talking (its own detector) and what you said is going up: 0..1 of it has. -1 while you
// talk, before you have, or once the mic is closed.
float mic_send_progress();
void commit();  // user tapped: end the utterance now
// Closes the call's mic and hands over what it holds but has not sent (the falling-back turn keeps it).
std::vector<int16_t> take_mic();
void cancel(uint32_t turn);  // abandon that turn (stops the bot's reply to it); the call stays up
void hang_up();  // close the call now (the puck goes to sleep); the next turn calls again
// Bots (agent ids) with an answer to a task that landed while no call with them was up. It is passed on as soon as
// a call with that bot starts, and the bot leaves this list.
std::vector<std::string> news();
// Work still on its way: a task the bot is running, or an answer owed to an earlier call (kept in memory only, so
// the puck stays out of deep sleep meanwhile).
bool work_pending();
// The bot whose page is shown. A task answer for a bot not shown waits (news()) instead of being said into its
// still-open call, where the app would drop it; it is passed on when its page is shown again.
void set_viewing(const std::string& agent);

}  // namespace voicecall
