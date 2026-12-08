#include "voicecall.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>
#include "audio.h"
#include "botlink.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "ext.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "grokbot.h"
#include "net.h"
#include "provider.h"
#include "resample.h"
#include "settings.h"
#include "util.h"
#include "ws.h"

static const char* TAG = "voicecall";
// These tasks never write flash, so their stacks can live in PSRAM; internal RAM is left for Wi-Fi, DMA and the
// display (on the board, internal stacks for all of them left Wi-Fi without memory at boot).
static constexpr UBaseType_t STACK_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

namespace voicecall {
namespace {

constexpr int RATE = audio::RATE;            // 24 kHz both ways, as the realtime API takes it
constexpr uint32_t IGNORE_MS = 250;          // the listen chime at the start of a turn
constexpr size_t SEND_MIN = RATE / 25;       // send the mic every 40 ms
constexpr size_t PREBUF_MAX = RATE * 10;     // mic kept while the call connects
constexpr int64_t IDLE_CLOSE_MS = 120000;    // hang up after this long without a turn
constexpr int64_t BROKEN_MS = 5 * 60000;     // after a failed setup, use the classic path this long
constexpr int64_t RESUME_MS = 5 * 60000;     // reconnect into the same conversation within this
constexpr size_t ASYNC_CHAR_LIMIT = 2000;    // the app's limit for one async update text
constexpr int VAD_SILENCE_MS = 800;          // pause that ends the user's turn (server default cuts mid-sentence)
constexpr int VAD_PREFIX_MS = 600;           // audio kept from before the server noticed speech (its 333 ms default
                                             // cut the first word or two of most turns: "What is the capital of
                                             // France" was heard as "The capital of France")
constexpr size_t PAD_SAMPLES = RATE * 8 / 10;  // silence sent after the mic closes, so server VAD can end a turn
constexpr int64_t NO_REPLY_MS = 12000;       // give up on a turn the server never answers (30 s felt hung)
// ...but once its reply is coming in, a weak link pauses: at -85 dBm a story stopped arriving for 12 s mid-reply
// and the turn was given up while it would have carried on. As long as the socket (ws.h io_timeout_ms).
constexpr int64_t STALL_MS = 30000;
constexpr size_t PLAY_MAX = RATE * 240;      // bot audio held beyond the speaker ring (10 s) for long replies,
constexpr size_t PLAY_BLOCK = RATE;          // in 1 s blocks, as many as PSRAM has room for...
constexpr size_t PLAY_SPARE = 1024 * 1024;   // ...leaving this much free (events, TLS, the UI)
constexpr int64_t FOLLOW_MS = 5 * 60000;     // chat-relay fallback: after a task, keep passing on what the bot says
constexpr int FOLLOW_POLL_MS = 5000;
// Tasks relayed by the harness: the bot answers on the call's channel, whenever its work lands (seen: 9 min later,
// from a subagent). Watch those channels this long after the task or its last update, and keep the line up for
// HOLD_MS meanwhile; what lands after a hang-up is passed on in the next call with that bot.
constexpr int64_t OWED_MS = 30 * 60000;
constexpr int64_t HOLD_MS = 5 * 60000;
constexpr int WATCH_POLL_MS = 4000;

Hooks s_h{};

int64_t mono_ms() { return esp_timer_get_time() / 1000; }

std::string jstr(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

std::string print(cJSON* o) {  // frees o
    char* t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    std::string s = t ? t : "{}";
    cJSON_free(t);
    return s;
}

void post(botlink::Event::Type type, uint32_t turn, const std::string& text = {}, uint32_t start = 0,
          uint32_t samples = 0, bool auth = false) {
    if (s_h.post) s_h.post((int)type, turn, text, start, samples, auth);
}

// --------------------------------------------------------------- messages ---

struct Msg {
    enum Kind { Start, Commit, Cancel, Text, Closed, Send, HangUp } kind;
    uint32_t turn = 0;
    Bot bot;
    std::string text;        // Text: server event; Send: client frame
    bool create = false;     // Send: follow with response.create
    std::string instructions;  // Send: for that response.create
    std::string agent;       // Send: only on a call with this bot ("" = any)
    uint32_t gen = 0;        // Text/Closed: socket generation
    uint32_t played = 0;     // Cancel: audio::played() when the turn was cancelled (before the app flushed)
};

struct ToolJob {
    std::string call_id, name, args;
    uint32_t turn;
    Bot bot;             // the call's bot and harness call id, copied on the call task
    std::string harness_call;
};

QueueHandle_t s_q, s_tool_q, s_relay_q;

// Server events waiting for the call task, in bytes. On a weak link the call task can sit for seconds in a send while
// replies keep coming (50 audio events, 2 MB, ran PSRAM out and aborted), so past this big events are dropped.
constexpr size_t QUEUED_MAX = 768 * 1024;
constexpr size_t QUEUED_BIG = 8 * 1024;  // smaller events (turn ends, transcripts) always get in
std::atomic<size_t> s_queued{0};
bool s_queued_warned = false;

void enqueue(Msg* m, int wait_ms = 100) {
    const size_t n = m->kind == Msg::Text ? m->text.size() : 0;
    if (n >= QUEUED_BIG && s_queued.load() + n > QUEUED_MAX) {
        if (!s_queued_warned) ESP_LOGW(TAG, "falling behind: dropping server audio (%u KB queued)",
                                       (unsigned)(s_queued.load() / 1024));
        s_queued_warned = true;
        delete m;
        return;
    }
    s_queued += n;
    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, dropped %d", (int)m->kind);
        s_queued -= n;
        delete m;
    }
}

// ------------------------------------------------------------- call state ---
// Owned by the call task, except where noted.

ws::Client* s_sock = nullptr;
std::atomic<uint32_t> s_gen{0};  // bumps on every (re)connect; stale socket events are ignored
std::atomic<bool> s_ready{false};  // session.updated seen: the mic goes to the server from here on (app reads it)
bool s_first_flush = false;      // next mic send is what was held while connecting (trim its silence)

// The mic goes out at 16 kHz, the server's wideband rate and plenty for speech: a third less upload than 24 kHz,
// which counts on a weak link (at -87 dBm, 1 s sends of 24 kHz audio, 64 KB each, stalled behind one another).
// On a weak link (averaged below MIC_NARROW_RSSI when the call starts) it goes as 8 kHz mu-law, like a phone call:
// a sixth of the 24 kHz upload. At -86 dBm even 16 kHz kept the call task in sends while the reply piled up.
constexpr int MIC_SEND_RATE = 16000;
constexpr int MIC_NARROW_RSSI = -80;
bool s_mic_ulaw = false;  // this call's mic format (set with the session)

// The bot's voice on a weak link: 8 kHz mu-law from the server too (a sixth of 24 kHz PCM), widened to 24 kHz here.
// At -85 dBm the link carried ~24 KB/s and a long answer as 24 kHz PCM (~64 KB/s of base64) arrived at 0.4x real
// time: playback kept stalling, and after 5 minutes of it the server closed the call.
bool s_spk_ulaw = false;  // this call's reply format (set with the session)
int16_t s_up_prev = 0;    // last 8 kHz sample, for interpolating across chunks

int16_t unulaw(uint8_t u) {
    u = ~u;
    const int t = (((u & 0x0f) << 3) + 0x84) << ((u >> 4) & 7);
    return (int16_t)((u & 0x80) ? 0x84 - t : t - 0x84);
}

// mu-law at 8 kHz to 24 kHz PCM: decode, then three samples per input on a straight line from the previous one.
void ulaw8_to_pcm24(const std::string& raw, std::vector<int16_t>* out) {
    out->resize(raw.size() * 3);
    int16_t* o = out->data();
    for (unsigned char c : raw) {
        const int16_t x = unulaw(c);
        *o++ = (int16_t)(s_up_prev + (x - s_up_prev) / 3);
        *o++ = (int16_t)(s_up_prev + (x - s_up_prev) * 2 / 3);
        *o++ = x;
        s_up_prev = x;
    }
}

uint8_t ulaw(int16_t s) {
    const int sign = s < 0 ? 0x80 : 0;
    int v = std::min(sign ? -(int)s : (int)s, 32635) + 0x84;
    int exp = 7;
    for (int mask = 0x4000; (v & mask) == 0 && exp > 0; mask >>= 1) exp--;
    return (uint8_t)~(sign | (exp << 4) | ((v >> (exp + 3)) & 0x0f));
}

resample::Down<23, 7000, 2> s_down;    // to 16 kHz
resample::Down<31, 3500, 1> s_down8;   // to 8 kHz
Bot s_bot;                       // bot the call is set up for
std::string s_call_id;           // per call, sent to the harness
std::string s_conversation;      // realtime conversation id, for resumption
std::string s_conv_agent;
int64_t s_conv_at = 0;
int64_t s_last_use = 0;
std::atomic<int64_t> s_broken_until{0};
std::mutex s_agent_mu;
std::string s_call_agent;        // bot of the open call ("" = none); read by the relay task

void set_call_agent(const std::string& a) {
    std::lock_guard<std::mutex> lk(s_agent_mu);
    s_call_agent = a;
}

std::string call_agent() {
    std::lock_guard<std::mutex> lk(s_agent_mu);
    return s_call_agent;
}

// Work the harness relayed to a bot: its replies come back on "voice:<call id>" (read by the watch task).
struct Owed {
    std::string agent, session, channel;
    int64_t at = 0;  // task sent, or its last update passed on
};
std::mutex s_owed_mu;
std::vector<Owed> s_owed;
std::vector<std::string> s_news;  // agents with an answer waiting for their next call (s_owed_mu)
SemaphoreHandle_t s_watch_wake = nullptr;  // connect() and set_viewing() wake the watch task early
std::string s_viewing;  // the bot whose page the app shows (s_owed_mu)
// Answers passed into the call that it hasn't started saying yet (call task). A hang-up puts them back (a dot, and
// passed on again in the next call with that bot): seen when switching bots just as an answer came in.
std::string s_unspoken_agent;
std::vector<grokbot::BotMessage> s_unspoken;
void requeue_unspoken();

void drop_news(const std::string& agent) {  // s_owed_mu held
    s_news.erase(std::remove(s_news.begin(), s_news.end(), agent), s_news.end());
}

// Some owed work for this bot is recent enough to keep the line up for it.
bool holding_for(const std::string& agent) {
    std::lock_guard<std::mutex> lk(s_owed_mu);
    for (const auto& o : s_owed)
        if (o.agent == agent && mono_ms() - o.at < HOLD_MS) return true;
    return false;
}

// Harness session (per bot, fetched for each call).
struct SessionInfo {
    std::string agent;
    int64_t at = 0;
    std::string instructions;
    std::string tools_json = "[]";   // realtime tools array
    std::string receipt_output;      // send_task's immediate output (JSON)
    std::string receipt_instructions;
};
SessionInfo s_session;
std::mutex s_session_mu;  // read by the tool task

// Turn and response.
uint32_t s_turn = 0;
bool s_responding = false, s_drop_response = false;
bool s_pending_create = false;
std::string s_pending_instructions;
bool s_seg_started = false;
uint32_t s_seg_start = 0, s_seg_samples = 0;
std::string s_transcript;
int s_followups = 0;        // tool calls this response that will bring another response
uint32_t s_response_turn = 0;
std::atomic<int> s_relays{0};  // send_task relays in flight (keep the call up)
int64_t s_wait_since = 0;      // the live turn has been waiting for the bot since (0 = not waiting)
int64_t s_last_event = 0;      // last server event
bool s_unsolicited = false;    // the current response was not asked for by the user's turn (an async update)
// A turn was cancelled after the person stopped talking but before the server's reply to it began (a tap while the
// puck thinks): server VAD creates that reply on its own a moment later. Until then, the next response.created is
// that stale reply and gets cancelled. (Taken for an async update, it played the abandoned answer.) Only on that
// socket, and only until the next turn has spoken or committed: once it outlived a dropped call and cancelled the
// first reply on the next one.
int64_t s_stale_reply_until = 0;
bool s_bye = false;            // end_the_call in this response: hang up once it is done
// The bot's last audio item, to tell the server how much of it was heard when the user cuts in.
std::string s_item;            // item_id ("" = none, or fully heard)
int s_item_content = 0;        // its content_index
uint32_t s_item_start = 0, s_item_samples = 0;  // in audio::written() samples
// Talk-over (audio::duplex(): the mic has the puck's own voice taken out). As in the Grok Bot app, the mic then
// stays open while the bot thinks and speaks, and the server's VAD hearing the person is what interrupts the bot:
// the speaker stops, the rest of that reply is dropped, and the server is told how much of it was heard
// (conversation.item.truncate). The app sends no response.cancel for it: server VAD ends the reply itself.
bool s_caller_speaking = false;         // server VAD: between speech_started and speech_stopped
std::vector<std::string> s_cuts_owed;   // truncations to send again once the reply they cut has ended (as the app)
// Bot audio waiting for room in the speaker ring. The call task never blocks on the speaker: a reply longer than
// the ring would otherwise stall it, fill its queue and drop server events and the app's cancel.
// 1 s blocks in PSRAM, taken while free memory lasts and given back as they play. (A growing vector doubled itself
// past what PSRAM had free ~25 s into a long story and aborted; one big block found only 2.7 MB in one piece. The
// server sends 3-7x faster than real time: a 2-minute answer arrives in ~20 s.) The blocks hold IMA ADPCM, 4 bits a
// sample: ~3 MB free held 38 s of plain samples, so long answers lost their end. A reply that outgrows it all still
// loses its end, not a piece in the middle.
struct PlayBlock {
    uint8_t* d;      // PLAY_BLOCK samples, two a byte (low nibble first)
    size_t len, at;  // samples filled, samples decoded
};
struct Adpcm {
    int pred = 0, index = 0;
};
std::deque<PlayBlock> s_play;
size_t s_play_n = 0;           // samples held (including the decoded ones waiting in s_stage)
Adpcm s_enc, s_dec;            // one stream across the blocks
constexpr size_t STAGE = 1200;
EXT_RAM_BSS_ATTR int16_t s_stage[STAGE];  // decoded, waiting for room in the speaker ring (PSRAM where allowed)
size_t s_stage_n = 0, s_stage_at = 0;
uint32_t s_play_turn = 0;
bool s_play_full_warned = false;

constexpr int16_t ADPCM_STEP[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr int8_t ADPCM_INDEX[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

int16_t adpcm_step(Adpcm& st, uint8_t code) {
    const int step = ADPCM_STEP[st.index];
    int diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    st.pred = std::clamp(st.pred + ((code & 8) ? -diff : diff), -32768, 32767);
    st.index = std::clamp(st.index + ADPCM_INDEX[code], 0, 88);
    return (int16_t)st.pred;
}

uint8_t adpcm_encode(Adpcm& st, int16_t x) {
    int diff = x - st.pred, step = ADPCM_STEP[st.index];
    uint8_t code = 0;
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    if (diff >= step) code |= 4, diff -= step;
    if (diff >= step >> 1) code |= 2, diff -= step >> 1;
    if (diff >= step >> 2) code |= 1;
    adpcm_step(st, code);  // track what the decoder will rebuild
    return code;
}

size_t play_pending() { return s_play_n; }

void play_clear() {
    for (auto& b : s_play) heap_caps_free(b.d);
    s_play.clear();
    s_play_n = s_stage_n = s_stage_at = 0;
    s_enc = s_dec = Adpcm{};
}

// Holds pcm after what is already held; false when out of room (the rest of the reply is dropped).
bool play_hold(const int16_t* pcm, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s_play.empty() || s_play.back().len == PLAY_BLOCK) {
            uint8_t* d = nullptr;
            if (s_play_n + PLAY_BLOCK <= PLAY_MAX && heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > PLAY_SPARE + PLAY_BLOCK)
                d = (uint8_t*)heap_caps_malloc(PLAY_BLOCK / 2, MALLOC_CAP_SPIRAM);
            if (!d) return false;
            if (s_play.empty() && !s_play_full_warned)
                ESP_LOGI(TAG, "long reply: holding it (%u KB PSRAM free)",
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
            s_play.push_back({d, 0, 0});
        }
        PlayBlock& b = s_play.back();
        const uint8_t code = adpcm_encode(s_enc, pcm[i]);
        if (b.len & 1) b.d[b.len / 2] |= code << 4;
        else b.d[b.len / 2] = code;
        b.len++;
        s_play_n++;
    }
    return true;
}

// Mic (feed() runs on the mic task).
std::mutex s_mic_mu;
bool s_mic_on = false;    // listening for the turn's speech
bool s_mic_over = false;  // talk-over: the person has stopped, and the mic stays open while the bot thinks and speaks
// While the bot has the turn, the open mic only goes up once the puck hears something in it (the last OVER_PREROLL
// goes first, so the server gets the start of it), and stops again after OVER_QUIET_MS of quiet. The app streams
// all the time; here that costs too much. On a weak link (-85 dBm) the reply fills the downlink, the mic piled up
// 10 s behind it, the person would have been heard seconds late, and after 50 s of it the call dropped. And it is
// mostly nothing: the room, and what the echo canceller left of the puck's own voice. The server's VAD still
// decides what is speech: opening for a noise only costs a second of upload.
// What a slow link still costs: the server's "speech started" comes in order, behind the reply still arriving (a
// two-minute story takes ~25 s to arrive at -86 dBm), so talking over a long reply while it is still coming in
// stops it late. A tap doesn't wait: it hangs up. (Deciding it here instead, from how loud the mic is, was tried:
// it stopped the bot within 2.8 s, and once with nobody talking, on what the canceller had left of its voice.)
constexpr size_t OVER_PREROLL = audio::RATE * 8 / 10;
constexpr uint32_t OVER_VOICED_MS = 90;   // this long above the background opens it
constexpr uint32_t OVER_QUIET_MS = 1500;  // and this long back in it closes it (the server's VAD needs 800 ms)
constexpr float OVER_MIN_RMS = 250.0f;    // about -42 dBFS: under it, it isn't someone talking to the puck
std::vector<int16_t> s_over_pre;          // the last OVER_PREROLL of the mic while closed
float s_over_floor = 0;
uint32_t s_over_voiced = 0, s_over_quiet = 0;
bool s_over_open = false;
uint32_t s_mic_turn = 0;
uint32_t s_mic_ms = 0;
std::vector<int16_t> s_mic;
// Sending progress for the screen (mic_send_progress): the puck's own end-of-speech detector (as the classic path's:
// 200 ms above 3x the background starts speech, 900 ms of quiet ends it), and how much of what the mic captured has
// gone up. Under s_mic_mu, except s_mic_done (also bumped by the call task's sends).
float s_lv_floor = 0;
uint32_t s_lv_voiced = 0, s_lv_quiet = 0;
bool s_lv_speech = false, s_lv_ended = false;
uint64_t s_mic_captured = 0;            // samples put in s_mic this turn
uint64_t s_lv_end_at = 0;               // s_mic_captured when the speech ended
uint64_t s_lv_left = 0;                 // samples still to go up at that moment
std::atomic<uint64_t> s_mic_done{0};    // samples sent, or cut as silence (they never need to go up)

// After a failed setup, use the classic path for a while, if there is one (it needs the xAI key).
void mark_broken() {
    if (!settings::get().api_key.empty()) s_broken_until = mono_ms() + BROKEN_MS;
}

bool turn_live(uint32_t t) { return t && s_h.current && s_h.current() == t; }

// --------------------------------------------------------------- socket ---

// Traffic on the open call, logged every 5 s: shows whether the mic actually goes out and replies come back.
uint32_t s_tx_bytes = 0, s_rx_bytes = 0;
int64_t s_traffic_at = 0;

bool send(const std::string& frame) {
    if (!s_sock) return false;
    bool ok = ws::send_text(s_sock, frame);
    if (ok) s_tx_bytes += frame.size();
    if (!ok) ESP_LOGW(TAG, "send failed (%u bytes)", (unsigned)frame.size());
    return ok;
}

void send_type(const char* type) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", type);
    send(print(o));
}

void response_create(const std::string& instructions) {
    if (s_responding) {  // one response at a time: ask again once this one is done
        s_pending_create = true;
        s_pending_instructions = instructions;
        return;
    }
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "response.create");
    if (!instructions.empty()) {
        cJSON* r = cJSON_AddObjectToObject(o, "response");
        cJSON_AddStringToObject(r, "instructions", instructions.c_str());
    }
    send(print(o));
    s_responding = true;  // until response.done; avoids a second create racing the first
}

// Speech into the mic's buffer (s_mic_mu held), without asking for memory that isn't there: an allocation that fails
// restarts the puck. When the buffer would have to grow and PSRAM has no piece that big (890 KB free, in pieces, after
// another assistant's slow call on a weak link, 2026-12-02), the oldest audio makes room instead.
void mic_add(const int16_t* pcm, size_t n) {
    if (s_mic.size() + n > s_mic.capacity()) {
        const size_t grown = std::max(s_mic.capacity() * 2, s_mic.size() + n);
        if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < (grown + 1024) * sizeof(int16_t)) {
            const size_t drop = std::min(s_mic.size(), n);
            s_mic.erase(s_mic.begin(), s_mic.begin() + drop);
            s_mic_done += drop;
            if (s_mic.size() + n > s_mic.capacity()) return;  // no room even for this
        }
    }
    s_mic.insert(s_mic.end(), pcm, pcm + n);
}

// Room in the mic's buffer for all it may hold, once (s_mic_mu held). Grown as it filled, the buffer doubled each
// time: past 5 s of speech that asks for a megabyte in one piece while the half one is still held, and a puck short of
// PSRAM (a slow call on a weak link, after other assistants' calls) restarted there, out of memory (2026-12-02).
// Only when there is plainly room: an allocation that fails restarts the puck.
void reserve_mic() {
    const size_t want = PREBUF_MAX + RATE;
    if (s_mic.capacity() >= want) return;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) > 2 * want * sizeof(int16_t)) s_mic.reserve(want);
}

void hang_up(const char* why, bool graceful = true) {
    if (!s_sock) return;
    ESP_LOGI(TAG, "hang up (%s)", why);
    requeue_unspoken();
    set_call_agent("");
    s_gen++;
    {
        // The mic's buffer goes back with the call, before the socket is closed: closing takes seconds on a weak
        // link, and another assistant's call may start meanwhile.
        std::lock_guard<std::mutex> lk(s_mic_mu);
        if (!s_mic_on && !s_mic_over) std::vector<int16_t>().swap(s_mic);
    }
    ws::close(s_sock, graceful);
    s_sock = nullptr;
    s_ready = false;
    s_responding = s_pending_create = false;
    s_stale_reply_until = 0;
    s_item.clear();
    s_caller_speaking = false;
    s_cuts_owed.clear();
    play_clear();
    // The mic's buffer goes back with the call (half a megabyte): another assistant's call may be next.
    std::lock_guard<std::mutex> lk(s_mic_mu);
    if (!s_mic_on && !s_mic_over) std::vector<int16_t>().swap(s_mic);
}

std::string lang_hint(const Bot& b) {
    std::string l = b.voice_lang == "auto" ? "" : b.voice_lang;  // the bot's language in the Grok Bot app
    for (auto& c : l) c = c == '_' ? '-' : (char)std::tolower((unsigned char)c);
    return l == "auto" ? "" : l;
}

float voice_speed(const Bot& b) {
    return std::clamp(b.voice_speed > 0 ? b.voice_speed : settings::get().speed, 0.7f, 1.5f);
}

// Fetched for every call (side by side with the key, so it costs no time): the instructions carry the bot's recent
// chat, and a cached copy would not know what landed since (the bot said "not ready yet" about a posted answer).
grokbot::Err load_session(const Bot& b) {
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "agentId", b.remote_id.c_str());
    cJSON_AddStringToObject(req, "agentName", b.name.c_str());
    const std::string lang = lang_hint(b);
    if (!lang.empty()) cJSON_AddStringToObject(req, "spokenLanguage", lang.c_str());
    cJSON_AddBoolToObject(req, "hasSpeedSetting", b.voice_speed > 0);
    void* out = nullptr;
    grokbot::Err e = grokbot::voice_harness("VoiceCallHarnessSession", print(req), &out);
    if (e != grokbot::Err::Ok) return e;
    cJSON* res = (cJSON*)out;
    SessionInfo si;
    si.agent = b.remote_id;
    si.at = mono_ms();
    si.instructions = jstr(res, "instructions");
    cJSON* tools = cJSON_CreateArray();
    const cJSON* t;
    cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(res, "tools")) {
        cJSON* d = cJSON_CreateObject();
        std::string type = jstr(t, "type");
        cJSON_AddStringToObject(d, "type", type.empty() ? "function" : type.c_str());
        cJSON_AddStringToObject(d, "name", jstr(t, "name").c_str());
        cJSON_AddStringToObject(d, "description", jstr(t, "description").c_str());
        const cJSON* p = cJSON_GetObjectItemCaseSensitive(t, "parameters");
        if (p) cJSON_AddItemToObject(d, "parameters", cJSON_Duplicate(p, true));
        cJSON_AddItemToArray(tools, d);
    }
    si.tools_json = print(tools);
    const cJSON* receipt = cJSON_GetObjectItemCaseSensitive(res, "receipt");
    if (cJSON_IsObject(receipt)) {
        const cJSON* ro = cJSON_GetObjectItemCaseSensitive(receipt, "output");
        if (ro) {
            char* txt = cJSON_PrintUnformatted(ro);
            si.receipt_output = txt ? txt : "";
            cJSON_free(txt);
        }
        si.receipt_instructions = jstr(receipt, "instructions");
    }
    cJSON_Delete(res);
    ESP_LOGI(TAG, "harness session: %u chars of instructions, tools %s", (unsigned)si.instructions.size(),
             si.tools_json.size() > 200 ? (si.tools_json.substr(0, 200) + "…").c_str() : si.tools_json.c_str());
    std::lock_guard<std::mutex> lk(s_session_mu);
    s_session = std::move(si);
    return grokbot::Err::Ok;
}

std::string session_update(const Bot& b) {
    std::lock_guard<std::mutex> lk(s_session_mu);
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "session.update");
    cJSON* s = cJSON_AddObjectToObject(o, "session");
    if (!b.voice.empty()) cJSON_AddStringToObject(s, "voice", b.voice.c_str());
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(s, "resumption"), "enabled", true);
    cJSON_AddStringToObject(s, "instructions", s_session.instructions.c_str());
    cJSON* td = cJSON_AddObjectToObject(s, "turn_detection");
    cJSON_AddStringToObject(td, "type", "server_vad");
    cJSON_AddNumberToObject(td, "silence_duration_ms", VAD_SILENCE_MS);
    cJSON_AddNumberToObject(td, "prefix_padding_ms", VAD_PREFIX_MS);
    cJSON* audio = cJSON_AddObjectToObject(s, "audio");
    cJSON* in = cJSON_AddObjectToObject(audio, "input");
    cJSON* inf = cJSON_AddObjectToObject(in, "format");
    const int sig = net::rssi_avg();
    s_mic_ulaw = sig != 0 && sig < MIC_NARROW_RSSI;
    if (s_mic_ulaw) {
        ESP_LOGI(TAG, "weak link (%d dBm): the mic and the reply go as 8 kHz mu-law", sig);
        cJSON_AddStringToObject(inf, "type", "audio/pcmu");
    } else {
        cJSON_AddStringToObject(inf, "type", "audio/pcm");
        cJSON_AddNumberToObject(inf, "rate", MIC_SEND_RATE);
    }
    cJSON* tr = cJSON_AddObjectToObject(in, "transcription");
    cJSON_AddStringToObject(tr, "model", "grok-transcribe");
    const std::string lang = lang_hint(b);
    if (!lang.empty()) cJSON_AddStringToObject(tr, "language_hint", lang.c_str());
    cJSON* out = cJSON_AddObjectToObject(audio, "output");
    cJSON* outf = cJSON_AddObjectToObject(out, "format");
    s_spk_ulaw = s_mic_ulaw;  // same rule: a weak link when the call starts
    if (s_spk_ulaw) {
        cJSON_AddStringToObject(outf, "type", "audio/pcmu");
    } else {
        cJSON_AddStringToObject(outf, "type", "audio/pcm");
        cJSON_AddNumberToObject(outf, "rate", RATE);
    }
    cJSON_AddNumberToObject(out, "speed", voice_speed(b));
    cJSON* tools = cJSON_Parse(s_session.tools_json.c_str());
    cJSON_AddItemToObject(s, "tools", tools ? tools : cJSON_CreateArray());
    return print(o);
}

// The call key is fetched on its own task while the call task loads the bot's instructions: the two HTTPS requests
// run side by side, like the app, instead of one after the other.
struct MintJob {
    grokbot::VoiceSecret sec;
    grokbot::Err err = grokbot::Err::Failed;
    int64_t ms = 0;
};
MintJob s_mint;
QueueHandle_t s_mint_q;
SemaphoreHandle_t s_mint_done;

void mint_task(void*) {
    for (;;) {
        uint8_t go;
        if (xQueueReceive(s_mint_q, &go, portMAX_DELAY) != pdTRUE) continue;
        const int64_t t = mono_ms();
        s_mint.err = grokbot::mint_voice_secret(&s_mint.sec);
        s_mint.ms = mono_ms() - t;
        xSemaphoreGive(s_mint_done);
    }
}

int64_t s_connect_at = 0;  // when the last connect started, for the session-ready log

// Blocking setup; on failure returns false with *auth set for sign-in problems.
bool connect(const Bot& b, bool* auth) {
    s_stale_reply_until = 0;
    *auth = false;
    hang_up("new call", false);  // no need to wait for the old call's goodbye
    const int64_t t0 = mono_ms();
    s_connect_at = t0;
    xSemaphoreTake(s_mint_done, 0);  // a late answer from an abandoned setup
    s_mint = MintJob{};
    uint8_t go = 1;
    xQueueSend(s_mint_q, &go, 0);
    grokbot::Err e = load_session(b);
    const int64_t bot_ms = mono_ms() - t0;
    grokbot::VoiceSecret sec;
    if (xSemaphoreTake(s_mint_done, pdMS_TO_TICKS(40000)) != pdTRUE) {
        if (e == grokbot::Err::Ok) e = grokbot::Err::Network;
    } else {
        if (e == grokbot::Err::Ok) e = s_mint.err;
        sec = s_mint.sec;
    }
    const int64_t key_ms = s_mint.ms;
    if (e != grokbot::Err::Ok) {
        *auth = e == grokbot::Err::Unauthorized;
        ESP_LOGW(TAG, "setup failed: %s", grokbot::err_str(e));
        return false;
    }
    std::string url = sec.websocket_url;
    url += url.find('?') == std::string::npos ? "?" : "&";
    url += "model=" + sec.model;
    if (b.remote_id == s_conv_agent && !s_conversation.empty() && mono_ms() - s_conv_at < RESUME_MS)
        url += "&conversation_id=" + s_conversation;
    else
        s_conversation.clear();

    const int64_t t_sock = mono_ms();
    ws::Options opt;
    opt.url = url;
    opt.subprotocol = "xai-client-secret." + sec.client_secret;
    const uint32_t gen = ++s_gen;
    std::string err;
    ws::Client* c = ws::open(
        opt,
        [gen](std::string&& msg) {
            Msg* m = new Msg{Msg::Text};
            m->text = std::move(msg);
            m->gen = gen;
            enqueue(m, 500);
        },
        [gen](int code, const std::string& reason) {
            ESP_LOGW(TAG, "socket closed %d %s", code, reason.c_str());
            Msg* m = new Msg{Msg::Closed};
            m->gen = gen;
            m->text = reason;
            enqueue(m, 500);
        },
        &err);
    if (!c) {
        ESP_LOGW(TAG, "realtime connect failed: %s", err.c_str());
        return false;
    }
    s_sock = c;
    s_bot = b;
    set_call_agent(b.remote_id);
    {
        // An answer waiting for this bot: have the watch task pass it on now.
        std::lock_guard<std::mutex> lk(s_owed_mu);
        if (std::find(s_news.begin(), s_news.end(), b.remote_id) != s_news.end() && s_watch_wake)
            xSemaphoreGive(s_watch_wake);
    }
    s_call_id = "call-" + util::uuid4();
    s_ready = false;
    s_first_flush = true;  // the first send after session ready carries what the mic held meanwhile
    s_responding = s_pending_create = false;
    s_caller_speaking = false;
    s_cuts_owed.clear();
    send(session_update(b));
    ESP_LOGI(TAG, "call up with %s (%s) in %lld ms: key %lld ms and bot %lld ms side by side, socket %lld ms",
             b.name.c_str(), sec.model.c_str(), (long long)(mono_ms() - t0), (long long)key_ms, (long long)bot_ms,
             (long long)(mono_ms() - t_sock));
    return true;
}

// ------------------------------------------------------------------- mic ---

// What the mic held while the call connected starts with the silence before the person spoke. On a weak link
// uploading all of it (up to 10 s) delayed their words by seconds and once garbled them: keep from shortly
// before the first frame clearly above the background, or only the last 300 ms if nobody has spoken yet.

void trim_leading_silence(std::vector<int16_t>& pcm) {
    constexpr size_t F = RATE / 50;  // 20 ms frames
    const size_t frames = pcm.size() / F;
    if (frames < 25) return;  // under half a second: nothing worth trimming
    std::vector<float> r(frames);
    for (size_t f = 0; f < frames; f++) {
        double sum = 0;
        for (size_t i = 0; i < F; i++) {
            const double v = pcm[f * F + i];
            sum += v * v;
        }
        r[f] = (float)std::sqrt(sum / F);
    }
    std::vector<float> sorted(r);
    std::nth_element(sorted.begin(), sorted.begin() + frames / 5, sorted.end());
    const float thr = std::max(3.0f * sorted[frames / 5], 300.0f);  // 3x the background (20th percentile)
    size_t first = frames;
    for (size_t f = 0; f < frames; f++)
        if (r[f] > thr) {
            first = f;
            break;
        }
    const size_t keep = first == frames ? std::min<size_t>(15, frames) : std::min<size_t>(20, first) + (frames - first);
    if (keep >= frames) return;
    ESP_LOGI(TAG, "held mic: dropped %u ms of silence, sending %u ms", (unsigned)((frames - keep) * 20),
             (unsigned)(keep * 20));
    pcm.erase(pcm.begin(), pcm.end() - keep * F - (pcm.size() % F));
}

// The mic piled up because sends are slow (an uplink weaker than the mic stream), or while a call connects: cut
// long pauses in it down to 1 s. Speech is kept whole, and server VAD needs only 800 ms of quiet to end the turn. At -88 dBm the uplink
// carried ~6 KB/s, the call task sat in sends while the server's "speech stopped" waited unread, the mic kept
// streaming silence after the question, and a send finally timed out and dropped the call.
void squeeze_silence(std::vector<int16_t>& pcm) {
    constexpr size_t F = RATE / 50;  // 20 ms frames
    constexpr size_t KEEP = 50;      // longest pause kept: 1 s
    const size_t frames = pcm.size() / F;
    if (frames < 5) return;
    std::vector<float> r(frames);
    for (size_t f = 0; f < frames; f++) {
        double sum = 0;
        for (size_t i = 0; i < F; i++) {
            const double v = pcm[f * F + i];
            sum += v * v;
        }
        r[f] = (float)std::sqrt(sum / F);
    }
    std::vector<float> sorted(r);
    std::nth_element(sorted.begin(), sorted.begin() + frames / 5, sorted.end());
    const float thr = std::max(3.0f * sorted[frames / 5], 300.0f);  // as trim_leading_silence
    // In place: the frames kept slide down over the cut ones. A second buffer as big as the held mic (175 KB for
    // 3.6 s, 480 KB at most) restarted a puck at -90 dBm, where the mic piles up behind a send that waits while
    // PSRAM is in pieces (2026-12-02; realtime.cpp's does the same since 2026-12-01).
    size_t w = 0, quiet = 0;
    for (size_t f = 0; f < frames; f++) {
        quiet = r[f] > thr ? 0 : quiet + 1;
        if (quiet > KEEP) continue;
        if (w != f * F) memmove(&pcm[w], &pcm[f * F], F * sizeof(int16_t));
        w += F;
    }
    const size_t rest = pcm.size() - frames * F;
    if (rest && w != frames * F) memmove(&pcm[w], &pcm[frames * F], rest * sizeof(int16_t));
    w += rest;
    if (w == pcm.size()) return;
    ESP_LOGI(TAG, "mic held up: cut %u ms of pauses out of %u ms", (unsigned)((pcm.size() - w) * 1000 / RATE),
             (unsigned)(pcm.size() * 1000 / RATE));
    pcm.resize(w);
}

// One pass of flush_mic: true when it sent some and more waits. A second of the mic at most (the passes are 20 ms
// apart, so what was held still goes up 50 times faster than it was said): what a slow send or a connecting call had
// piled up went out in one piece before, a copy of it, that again at the call's rate, again as bytes and again as
// base64, most of a megabyte asked for at once where memory is shortest. Trimmed and squeezed where it is.
// The part is as long as memory has room for: while it goes up it is held as samples, as those at the call's rate, as
// bytes and twice as base64 (the text and its frame), PART_BYTES a sample at the most. With no room for even the
// shortest, it waits where it is for a later pass (a reply playing out gives memory back), and a turn that never gets
// its speech up ends as one with no reply. Taken regardless, it restarted the puck (2026-12-03).
constexpr size_t PART_BYTES = 9;
bool flush_part(bool force) {
    if (!s_ready) return false;
    std::vector<int16_t> pcm;
    bool more = false;
    {
        std::lock_guard<std::mutex> lk(s_mic_mu);
        if (s_mic.empty() || (!force && s_mic.size() < SEND_MIN)) return false;
        const size_t fits = util::room() / PART_BYTES;
        if (fits < SEND_MIN) {
            static int64_t told_at = 0;
            if (mono_ms() - told_at >= 2000) {
                told_at = mono_ms();
                ESP_LOGW(TAG, "no memory to send the mic (largest free block %u KB): it waits",
                         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
            }
            return false;
        }
        static int64_t squeezed_at = 0;
        const size_t before = s_mic.size();
        if (s_first_flush) {
            s_first_flush = false;
            trim_leading_silence(s_mic);
        } else if (s_mic.size() >= 2 * (size_t)RATE && mono_ms() - squeezed_at >= 1000) {
            squeezed_at = mono_ms();
            squeeze_silence(s_mic);
        }
        s_mic_done += before - s_mic.size();  // cut silence: nothing left to send of it
        if (s_mic.empty()) return false;
        const size_t take = std::min({s_mic.size(), (size_t)RATE, fits});
        pcm.assign(s_mic.begin(), s_mic.begin() + take);
        s_mic.erase(s_mic.begin(), s_mic.begin() + take);  // in place: the buffer keeps its room (reserve_mic)
        more = !s_mic.empty();
    }
    std::vector<int16_t> out;
    std::vector<uint8_t> bytes;
    if (s_mic_ulaw) {
        s_down8.run(pcm.data(), pcm.size(), &out);
        bytes.resize(out.size());
        for (size_t i = 0; i < out.size(); i++) bytes[i] = ulaw(out[i]);
    } else {
        s_down.run(pcm.data(), pcm.size(), &out);
        bytes.resize(out.size() * sizeof(int16_t));
        memcpy(bytes.data(), out.data(), bytes.size());
    }
    // Chunks of at most ~1 s so a long pre-roll does not make one huge frame.
    const size_t per_s = s_mic_ulaw ? 8000 : MIC_SEND_RATE * sizeof(int16_t);
    size_t counted = 0;
    bool sent = true;
    for (size_t at = 0; at < bytes.size(); at += per_s) {
        const size_t n = std::min<size_t>(per_s, bytes.size() - at);
        std::string b64 = util::base64(bytes.data() + at, n);
        std::string frame;
        frame.reserve(b64.size() + 64);
        frame = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
        frame += b64;
        frame += "\"}";
        if (!send(frame)) {
            sent = false;
            break;
        }
        const size_t upto = pcm.size() * (at + n) / bytes.size();
        s_mic_done += upto - counted;
        counted = upto;
    }
    s_mic_done += pcm.size() - counted;  // a failed send: the call is going down, nothing is waiting on it
    return more && sent;
}

// The mic's audio up. force: all of it now (the session came up, or your turn is being closed), whatever its size.
void flush_mic(bool force) {
    while (flush_part(force) && force) {
    }
}

// The mic closes once server VAD says the user stopped, but the server may already have heard speech start again
// (a pause mid-sentence). Without more audio it would wait forever for that segment to end: send silence so it can.
void pad_silence() {
    if (!s_ready) return;
    // Made when it is sent, once a turn: kept ready, the two frames held 85 KB for good after the first call.
    std::string frame = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
    if (s_mic_ulaw) {
        std::vector<uint8_t> quiet(PAD_SAMPLES / 3, 0xff);  // mu-law silence
        frame += util::base64(quiet.data(), quiet.size());
    } else {
        std::vector<int16_t> zeros(PAD_SAMPLES * MIC_SEND_RATE / RATE, 0);
        frame += util::base64((const uint8_t*)zeros.data(), zeros.size() * sizeof(int16_t));
    }
    frame += "\"}";
    send(frame);
}

void mic_off() {
    std::lock_guard<std::mutex> lk(s_mic_mu);
    s_mic_on = false;
}

// The person's part of the turn is over (they stopped, or the bot started on its own): with talk-over, the mic stays
// open for them to cut in.
void mic_over(uint32_t turn) {
    std::lock_guard<std::mutex> lk(s_mic_mu);
    s_mic_on = false;
    if (!audio::duplex()) return;
    if (!s_mic_over) {
        s_over_pre.clear();
        s_over_floor = 0;
        s_over_voiced = s_over_quiet = 0;
        s_over_open = false;
    }
    s_mic_over = true;
    s_mic_turn = turn;
}

// Talk-over, the bot has the turn (s_mic_mu held): what of the mic goes up (see OVER_PREROLL). Returns false while
// it holds the audio back.
bool over_gate(const int16_t* pcm, size_t n, uint32_t ms) {
    double acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)pcm[i] * pcm[i];
    const float rms = (float)std::sqrt(acc / n);
    if (s_over_floor <= 0) s_over_floor = rms;
    const bool loud = rms > std::max(OVER_MIN_RMS, s_over_floor * 3);
    // The background: the room and what is left of the puck's own voice. Down fast, up slowly, and not at all
    // while something loud is on.
    if (!loud) s_over_floor += (rms - s_over_floor) * (rms < s_over_floor ? 0.2f : 0.05f);
    if (s_over_open) {
        s_over_quiet = loud ? 0 : s_over_quiet + ms;
        if (s_over_quiet < OVER_QUIET_MS) return true;
        s_over_open = false;
        s_over_voiced = 0;
        s_over_pre.clear();
        return false;
    }
    s_over_voiced = loud ? s_over_voiced + ms : (s_over_voiced > ms ? s_over_voiced - ms : 0);
    if (s_over_voiced >= OVER_VOICED_MS) {
        ESP_LOGI(TAG, "something over the bot (level %.0f, background %.0f): the mic goes up", rms, s_over_floor);
        s_over_open = true;
        s_over_quiet = 0;
        mic_add(s_over_pre.data(), s_over_pre.size());
        s_mic_captured += s_over_pre.size();
        s_over_pre.clear();
        return true;
    }
    s_over_pre.insert(s_over_pre.end(), pcm, pcm + n);
    if (s_over_pre.size() > OVER_PREROLL) s_over_pre.erase(s_over_pre.begin(), s_over_pre.end() - OVER_PREROLL);
    return false;
}

// conversation.item.truncate for the bot's last audio item, if `played` (audio::played()) is before its end: tells
// the server how much of it was heard, so the model doesn't assume the rest was. "" when all of it was.
std::string truncate_frame(uint32_t played) {
    if (s_item.empty() || played >= s_item_start + s_item_samples) return {};
    const uint32_t heard = played > s_item_start ? played - s_item_start : 0;
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "conversation.item.truncate");
    cJSON_AddStringToObject(o, "item_id", s_item.c_str());
    cJSON_AddNumberToObject(o, "content_index", s_item_content);
    cJSON_AddNumberToObject(o, "audio_end_ms", (double)((uint64_t)heard * 1000 / RATE));
    ESP_LOGI(TAG, "cut in after %u of %u ms", (unsigned)((uint64_t)heard * 1000 / RATE),
             (unsigned)((uint64_t)s_item_samples * 1000 / RATE));
    return print(o);
}

// -------------------------------------------------------------- speaking ---

// The realtime transcript can carry markup meant for the model, e.g. "<response_segment_0_already_spoken> … </…>"
// wrapping a repeat of what was already said. Drop those segments, and any other tag, before showing the words.
std::string clean_transcript(const std::string& in) {
    auto tag_at = [&](size_t i, std::string* name, bool* closing) -> size_t {  // returns the length, 0 = not a tag
        size_t j = i + 1;
        *closing = j < in.size() && in[j] == '/';
        if (*closing) j++;
        const size_t start = j;
        if (j >= in.size() || !(std::isalpha((unsigned char)in[j]) || in[j] == '_')) return 0;
        while (j < in.size() && (std::isalnum((unsigned char)in[j]) || in[j] == '_' || in[j] == '-')) j++;
        if (j == start || j >= in.size() || in[j] != '>') return 0;
        *name = in.substr(start, j - start);
        return j + 1 - i;
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        std::string name;
        bool closing = false;
        const size_t n = in[i] == '<' ? tag_at(i, &name, &closing) : 0;
        if (!n) {
            out += in[i++];
            continue;
        }
        i += n;
        if (!closing && name.find("already_spoken") != std::string::npos) {
            const size_t end = in.find("</" + name + ">", i);
            i = end == std::string::npos ? in.size() : end + name.size() + 3;
        }
    }
    std::string tidy;  // collapse the spaces the tags leave behind
    for (char c : out)
        if (!(c == ' ' && (tidy.empty() || tidy.back() == ' '))) tidy += c;
    while (!tidy.empty() && tidy.back() == ' ') tidy.pop_back();
    return tidy;
}

uint32_t response_turn() {
    // Speech the bot starts on its own (an async update) while no turn is live gets a turn of its own.
    if (turn_live(s_turn)) return s_turn;
    uint32_t t = s_h.adopt ? s_h.adopt(s_bot.remote_id) : 0;
    if (t) s_turn = t;
    return t;
}

// Moves held audio into the speaker ring as room frees up (non-blocking; runs every call-task loop).
void drain_play() {
    if (!play_pending()) return;
    if (!turn_live(s_play_turn)) {  // the turn was cancelled (the app already flushed the speaker)
        play_clear();
        return;
    }
    for (;;) {
        if (s_stage_at == s_stage_n) {  // decode the next piece
            s_stage_at = s_stage_n = 0;
            while (!s_play.empty() && s_stage_n < STAGE) {
                PlayBlock& b = s_play.front();
                while (b.at < b.len && s_stage_n < STAGE) {
                    const uint8_t byte = b.d[b.at / 2];
                    s_stage[s_stage_n++] = adpcm_step(s_dec, (b.at & 1) ? byte >> 4 : byte & 0x0f);
                    b.at++;
                }
                if (b.at < b.len || (s_play.size() == 1 && b.len < PLAY_BLOCK)) break;  // stage full, or still filling
                heap_caps_free(b.d);
                s_play.pop_front();
            }
            if (!s_stage_n) break;
        }
        const size_t w = audio::play(s_stage + s_stage_at, s_stage_n - s_stage_at, 0);
        s_stage_at += w;
        s_play_n -= w;
        if (s_stage_at < s_stage_n) break;  // the speaker ring is full
    }
    if (!s_play_n) play_clear();
}

void on_audio(const char* b64) {
    if (s_drop_response) return;
    if (s_caller_speaking && audio::duplex()) {
        // Talk-over: nothing is played over the person while they speak (as the app). The reply is dropped whole,
        // so it doesn't come in halfway once they stop.
        s_drop_response = true;
        return;
    }
    if (!s_response_turn) s_response_turn = response_turn();
    const uint32_t turn = s_response_turn;
    if (!turn_live(turn)) {
        s_drop_response = true;
        return;
    }
    // Its memory first: an allocation that fails restarts the puck, and a reply with a piece missing doesn't. The
    // audio is held as bytes and as samples beside them (six times the bytes when it comes as 8 kHz mu-law). Asked
    // only once the bytes were taken, it restarted the puck there (2026-12-03).
    const size_t len = strlen(b64), bytes = len * 3 / 4;
    const size_t need = bytes + (s_spk_ulaw ? bytes * 6 : bytes);
    if (util::room() < need) {
        ESP_LOGW(TAG, "no memory for %u KB of the reply's audio (largest free block %u KB): dropped",
                 (unsigned)(need / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
        return;
    }
    std::string raw;
    if (!util::base64_decode(b64, len, &raw) || raw.size() < 2) return;
    std::vector<int16_t> pcm;
    if (s_spk_ulaw) {
        ulaw8_to_pcm24(raw, &pcm);
    } else {
        pcm.resize(raw.size() / 2);
        memcpy(pcm.data(), raw.data(), pcm.size() * 2);
    }
    const size_t n = pcm.size();
    if (play_pending() && s_play_turn != turn) play_clear();  // left over from a cancelled turn
    if (!s_seg_started) {
        s_seg_started = true;
        if (s_unsolicited) {  // the bot is saying what came in
            std::lock_guard<std::mutex> lk(s_owed_mu);
            s_unspoken.clear();
        }
        mic_over(turn);
        s_seg_start = audio::written() + (uint32_t)play_pending();  // where this segment will start playing
        s_seg_samples = 0;
        post(botlink::Event::SayStart, turn, botlink::speakable(clean_transcript(s_transcript)), s_seg_start);
    }
    size_t w = 0;
    if (!play_pending()) w = audio::play(pcm.data(), n, 0);
    if (w < n) {
        s_play_turn = turn;
        if (!play_hold(pcm.data() + w, n - w)) {
            ESP_LOGW(TAG, "reply too long to hold (%u s held), dropping the rest", (unsigned)(play_pending() / RATE));
            s_play_full_warned = true;
            s_drop_response = true;  // until the reply ends: its end is lost, not pieces of the middle
            return;
        }
    }
    s_seg_samples += n;
}

void end_of_response() {
    const uint32_t turn = s_response_turn;
    s_responding = false;
    if (s_seg_started) ext::on_reply_audio((uint32_t)((uint64_t)s_seg_samples * 1000 / RATE));
    if (s_seg_started) post(botlink::Event::SayDone, turn, {}, s_seg_start, std::max<uint32_t>(s_seg_samples, 1));
    const bool more = s_followups > 0 || s_pending_create;
    if (!more) s_wait_since = 0;
    s_seg_started = false;
    s_followups = 0;
    s_drop_response = false;
    // The reply the person talked over has ended: its item is complete now, so say again where it was cut.
    for (const std::string& cut : s_cuts_owed) send(cut);
    s_cuts_owed.clear();
    if (s_pending_create) {
        s_pending_create = false;
        response_create(s_pending_instructions);
    }
    if (!more && turn_live(turn)) {
        if (s_bye) post(botlink::Event::Bye, turn);
        post(botlink::Event::Done, turn);
    }
    s_response_turn = 0;
    if (s_bye && !more) {
        s_bye = false;
        s_item.clear();
        hang_up("the bot ended the call");
    }
}

// The server heard the person start talking while the bot thinks or speaks (talk-over: the mic stayed open). What
// the Grok Bot app does then: stop the speaker, drop the rest of that reply, and tell the server how much of it was
// heard. The turn carries on, listening: what they are saying is already going up.
void talk_over() {
    const uint32_t played = audio::played();  // before the app stops the speaker
    ESP_LOGI(TAG, "talked over (reply %s, speaker level %.2f, mic level %.2f)",
             s_responding ? "still arriving" : audio::playing() ? "playing out" : "not started", audio::out_level(),
             audio::mic_level());
    const std::string cut = truncate_frame(played);
    s_item.clear();
    if (s_responding) {
        s_drop_response = true;  // server VAD ends it; what is still on its way goes nowhere
        // A bare "answer now" that was queued behind it is theirs to supersede; one with instructions (a result
        // to report) still goes out once this reply has ended.
        if (s_pending_create && s_pending_instructions.empty()) s_pending_create = false;
    }
    play_clear();           // what the speaker ring had no room for yet
    s_seg_started = false;  // nothing more of that reply is shown or reported...
    s_response_turn = 0;    // ...and its end doesn't end the turn
    s_wait_since = 0;       // the person is talking: nothing is owed to the turn until they stop
    {
        std::lock_guard<std::mutex> lk(s_mic_mu);
        s_mic_on = true;
        s_mic_over = false;
        s_mic_turn = s_turn;
        s_mic_ms = IGNORE_MS + 1;  // no chime to skip
        s_lv_voiced = s_lv_quiet = 0;
        s_lv_speech = s_lv_ended = false;
    }
    if (!cut.empty()) {
        send(cut);
        if (s_responding) s_cuts_owed.push_back(cut);
    }
    post(botlink::Event::Interrupted, s_turn);
}

// ----------------------------------------------------------- server events ---

void on_event(const std::string& text) {
    s_last_event = mono_ms();
    cJSON* e = cJSON_ParseWithLength(text.data(), text.size());
    if (!cJSON_IsObject(e)) {
        cJSON_Delete(e);
        return;
    }
    const std::string type = jstr(e, "type");
    if (type == "response.output_audio.delta" || type == "response.audio.delta") {
        const cJSON* d = cJSON_GetObjectItemCaseSensitive(e, "delta");
        if (cJSON_IsString(d) && d->valuestring) on_audio(d->valuestring);
        const std::string item = jstr(e, "item_id");
        if (s_seg_started && !item.empty()) {
            s_item = item;
            const cJSON* ci = cJSON_GetObjectItemCaseSensitive(e, "content_index");
            s_item_content = cJSON_IsNumber(ci) ? ci->valueint : 0;
            s_item_start = s_seg_start;
            s_item_samples = s_seg_samples;
        }
    } else if (type == "session.updated") {
        if (!s_ready) {
            const cJSON* s = cJSON_GetObjectItemCaseSensitive(e, "session");
            const cJSON* td = s ? cJSON_GetObjectItemCaseSensitive(s, "turn_detection") : nullptr;
            char* tds = td ? cJSON_PrintUnformatted(td) : nullptr;
            const cJSON* au = s ? cJSON_GetObjectItemCaseSensitive(s, "audio") : nullptr;
            const cJSON* ao = au ? cJSON_GetObjectItemCaseSensitive(au, "output") : nullptr;
            const cJSON* af = ao ? cJSON_GetObjectItemCaseSensitive(ao, "format") : nullptr;
            char* afs = af ? cJSON_PrintUnformatted(af) : nullptr;
            const std::string aft = af ? jstr(af, "type") : "";
            if (!aft.empty()) s_spk_ulaw = aft == "audio/pcmu";  // what the server will actually send
            ESP_LOGI(TAG, "session ready %lld ms after the call started (turn_detection %s, reply %s)",
                 (long long)(mono_ms() - s_connect_at), tds ? tds : "?", afs ? afs : "?");
            cJSON_free(tds);
            cJSON_free(afs);
        }
        s_ready = true;
        flush_mic(true);
    } else if (type == "session.created") {
        // configured by our session.update
    } else if (type == "conversation.created") {
        const cJSON* c = cJSON_GetObjectItemCaseSensitive(e, "conversation");
        std::string id = c ? jstr(c, "id") : "";
        if (!id.empty()) {
            s_conversation = id;
            s_conv_agent = s_bot.remote_id;
            s_conv_at = mono_ms();
        }
    } else if (type == "input_audio_buffer.speech_started") {
        bool mine, over;
        {
            std::lock_guard<std::mutex> lk(s_mic_mu);
            mine = s_mic_on && s_mic_turn == s_turn;
            over = !mine && s_mic_over && s_mic_turn == s_turn;
        }
        s_caller_speaking = true;
        ESP_LOGI(TAG, "speech start");
        if (mine && turn_live(s_turn)) post(botlink::Event::Heard, s_turn);
        else if (over && turn_live(s_turn)) talk_over();
    } else if (type == "input_audio_buffer.speech_stopped") {
        bool mine;
        {
            std::lock_guard<std::mutex> lk(s_mic_mu);
            mine = s_mic_on && s_mic_turn == s_turn;
        }
        s_caller_speaking = false;
        if (mine) mic_over(s_turn);  // talk-over: it stays open, for cutting in
        else mic_off();
        ESP_LOGI(TAG, "speech end");
        flush_mic(true);
        if (mine) {
            s_stale_reply_until = 0;  // the reply coming now is this turn's
            pad_silence();
            s_wait_since = mono_ms();
        }
        if (mine && turn_live(s_turn)) post(botlink::Event::SpeechEnd, s_turn);
    } else if (type == "conversation.item.input_audio_transcription.completed") {
        std::string t = jstr(e, "transcript");
        if (t.empty()) t = jstr(e, "text");
        ESP_LOGI(TAG, "heard: %s", t.c_str());
        if (!t.empty() && turn_live(s_turn)) post(botlink::Event::UserText, s_turn, t);
    } else if (type == "response.created" && s_stale_reply_until && mono_ms() < s_stale_reply_until) {
        ESP_LOGI(TAG, "reply to a cancelled turn: cancelling it");
        s_stale_reply_until = 0;
        send_type("response.cancel");
        s_responding = true;
        s_unsolicited = false;
        s_seg_started = false;
        s_transcript.clear();
        s_followups = 0;
        s_response_turn = 0;
        s_drop_response = true;  // its audio goes nowhere; response.done ends it as usual
    } else if (type == "response.created") {
        ESP_LOGI(TAG, "reply started");
        s_stale_reply_until = 0;
        s_up_prev = 0;
        s_responding = true;
        s_play_full_warned = false;
        s_unsolicited = s_wait_since == 0;
        s_seg_started = false;
        s_transcript.clear();
        s_followups = 0;
        s_drop_response = false;
        s_response_turn = 0;
    } else if (type == "response.output_audio_transcript.delta" || type == "response.audio_transcript.delta") {
        s_transcript += jstr(e, "delta");
        // The first audio often arrives before its text: refresh the words as the transcript streams in (same
        // start, so it replaces the partial segment) instead of waiting for transcript.done, which left the
        // voice ahead of the text.
        static int64_t refreshed = 0;
        if (s_seg_started && turn_live(s_response_turn) && mono_ms() - refreshed >= 250) {
            refreshed = mono_ms();
            post(botlink::Event::SayStart, s_response_turn, botlink::speakable(clean_transcript(s_transcript)),
                 s_seg_start);
        }
    } else if (type == "response.output_audio_transcript.done" || type == "response.audio_transcript.done") {
        std::string t = jstr(e, "transcript");
        if (!t.empty()) s_transcript = t;
        ESP_LOGI(TAG, "said: %s", s_transcript.c_str());
        // Refresh the word pill with the whole text (same start: it replaces the partial segment).
        if (s_seg_started && turn_live(s_response_turn))
            post(botlink::Event::SayStart, s_response_turn, botlink::speakable(clean_transcript(s_transcript)), s_seg_start);
    } else if (type == "response.function_call_arguments.done") {
        ToolJob* j = new ToolJob;
        j->call_id = jstr(e, "call_id");
        j->name = jstr(e, "name");
        j->args = jstr(e, "arguments");
        j->turn = s_turn;
        j->bot = s_bot;
        j->harness_call = s_call_id;
        ESP_LOGI(TAG, "tool %s %s", j->name.c_str(), j->args.c_str());
        if (j->name != "end_the_call") s_followups++;
        else s_bye = true;
        if (j->call_id.empty() || xQueueSend(s_tool_q, &j, 0) != pdTRUE) {
            if (j->name != "end_the_call") s_followups--;
            delete j;
        }
    } else if (type == "response.done" || type == "response.cancelled") {
        const cJSON* r = cJSON_GetObjectItemCaseSensitive(e, "response");
        ESP_LOGI(TAG, "reply %s", r ? jstr(r, "status").c_str() : type.c_str());
        end_of_response();
    } else if (type == "error") {
        const cJSON* err = cJSON_GetObjectItemCaseSensitive(e, "error");
        std::string msg = err ? jstr(err, "message") : "";
        std::string code = err ? jstr(err, "code") : "";
        ESP_LOGW(TAG, "realtime error %s: %s", code.c_str(), msg.c_str());
        if (!s_ready) {  // the call never came up: this turn goes the classic way
            mark_broken();
            hang_up("error");
            s_bot = Bot{};
            if (turn_live(s_turn) && s_h.fallback) s_h.fallback(s_turn);
        }
    } else if (type == "ping" || type.rfind("rate_limits", 0) == 0) {
        // keep-alive / bookkeeping
    } else {
        ESP_LOGD(TAG, "event %s", type.c_str());
    }
    cJSON_Delete(e);
}

// ------------------------------------------------------------- call task ---

void on_start(Msg* m) {
    s_last_use = mono_ms();
    s_down.reset();
    s_down8.reset();
    s_wait_since = 0;
    s_turn = m->turn;
    {
        std::lock_guard<std::mutex> lk(s_mic_mu);
        s_mic.clear();
        s_mic_on = true;
        s_mic_turn = m->turn;
        s_mic_ms = 0;
    }
    const bool same_bot = s_sock && s_bot.remote_id == m->bot.remote_id && s_bot.voice == m->bot.voice;
    if (same_bot) {
        if (s_caller_speaking && audio::duplex()) {
            // Talk-over: the person started just as the last turn ended, and the server is already hearing them
            // through the mic that stayed open. Keep what it has; this turn has been heard.
            ESP_LOGI(TAG, "already talking: the new turn takes it from here");
            if (turn_live(m->turn)) post(botlink::Event::Heard, m->turn);
            return;
        }
        s_caller_speaking = false;
        send_type("input_audio_buffer.clear");
        return;
    }
    bool auth = false;
    if (!connect(m->bot, &auth)) {
        mic_off();
        if (auth) {
            post(botlink::Event::Error, m->turn, "Sign in to Grok Bot again", 0, 0, true);
            return;
        }
        mark_broken();
        if (turn_live(m->turn) && s_h.fallback) s_h.fallback(m->turn);
    }
}

// The mic was already closed by cancel() (a Start may have reopened it since: leave it alone).
void on_cancel(const Msg* m) {
    // A cancel can wait in the queue while the call task sits in a slow send; meanwhile the server's next reply may
    // have started a turn of its own (the bot speaking up). That reply isn't the cancelled turn's: leave it. (It
    // once hung up on the bot's own turn 8 ms after it began.)
    if (m->turn && s_response_turn && s_response_turn != m->turn) return;
    // The person had finished and the server's reply hasn't begun: it will, on its own (server VAD).
    s_stale_reply_until = s_wait_since && !s_responding ? mono_ms() + 8000 : 0;  // it came 0.6 s after a tap
    s_wait_since = 0;
    if (!s_sock) return;
    // Cut in while the bot's audio was still playing: tell the server what was actually heard, so the model does
    // not assume the user heard the whole reply. (The reply is often fully sent and only playing out locally.)
    const std::string truncate = truncate_frame(m->played);
    s_item.clear();
    if (s_responding && s_unsolicited && !s_seg_started) {
        // The bot is about to report work that landed (e.g. while a follow-up listen times out). Let it: its audio
        // adopts a turn of its own once it starts.
        s_response_turn = 0;
    } else if (s_responding && s_seg_started) {
        // Stopped (a tap, or talking over it) while the reply is still arriving. The server sends far faster than
        // real time, so the rest of it is already on its way and response.cancel can't recall it; whatever the
        // server says next (what it heard, its answer) queues behind it. A long story took 15 s to drain at
        // -85 dBm, longer than the listen window, and the next question went unanswered. Hanging up drops it: the
        // next turn opens a new call (a few seconds, the conversation resumes).
        hang_up("stopped mid-reply", false);
        return;
    } else if (s_responding) {
        send_type("response.cancel");
        s_drop_response = true;
        s_pending_create = false;
    }
    if (!truncate.empty()) send(truncate);
    // Talk-over, and the person started just as the turn ended on its own: the next turn takes what the server is
    // already hearing (on_start), so it stays.
    if (s_caller_speaking && audio::duplex()) return;
    s_caller_speaking = false;
    send_type("input_audio_buffer.clear");
}

void on_commit() {
    bool was_on;
    {
        std::lock_guard<std::mutex> lk(s_mic_mu);
        was_on = s_mic_on;
    }
    if (was_on) mic_over(s_turn);  // talk-over: open again for cutting in
    if (!s_sock || !was_on) return;
    flush_mic(true);
    s_stale_reply_until = 0;
    s_caller_speaking = false;  // the turn is ended by hand: the server's VAD isn't asked
    send_type("input_audio_buffer.commit");
    response_create("");
    s_wait_since = mono_ms();
}

void call_task(void*) {
    for (;;) {
        if (s_sock && mono_ms() - s_traffic_at >= 5000) {
            if (s_traffic_at)
                ESP_LOGI(TAG, "traffic 5 s: sent %u KB, received %u KB; free PSRAM %u KB, internal %u KB, %u queued",
                         (unsigned)(s_tx_bytes / 1024), (unsigned)(s_rx_bytes / 1024),
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                         (unsigned)uxQueueMessagesWaiting(s_q));
            s_traffic_at = mono_ms();
            s_tx_bytes = s_rx_bytes = 0;
        } else if (!s_sock) {
            s_traffic_at = 0;
        }
        // Everything waiting, not one message a pass: each pass also sends the mic, which on a weak uplink blocks.
        // One message a pass left the server's events 20 s behind at -86 dBm ("heard" 18 s late, 24 queued).
        Msg* m = nullptr;
        const int64_t pass_at = mono_ms();
        const bool active = s_sock != nullptr || s_wait_since != 0 || play_pending() > 0;
        TickType_t wait = active ? pdMS_TO_TICKS(20) : portMAX_DELAY;
        while (xQueueReceive(s_q, &m, wait) == pdTRUE) {
            wait = 0;
            if (!m) continue;
            if (m->kind == Msg::Text) {
                s_queued -= m->text.size();
                if (s_queued_warned && s_queued.load() < QUEUED_MAX / 2) s_queued_warned = false;
            }
            switch (m->kind) {
                case Msg::Start: on_start(m); break;
                case Msg::Commit: on_commit(); break;
                case Msg::Cancel: on_cancel(m); break;
                case Msg::HangUp: {
                    hang_up("sleep", false);
                    // ...and with no call left to hang up, the buffer goes back all the same (a turn that began
                    // since keeps its own: it is listening).
                    std::lock_guard<std::mutex> lk(s_mic_mu);
                    if (!s_mic_on && !s_mic_over) {
                        std::vector<int16_t>().swap(s_mic);
                        std::vector<int16_t>().swap(s_over_pre);
                    }
                    break;
                }
                case Msg::Text:
                    if (m->gen == s_gen.load() && s_sock) {
                        s_rx_bytes += m->text.size();
                        on_event(m->text);
                    }
                    break;
                case Msg::Closed:
                    if (m->gen == s_gen.load() && s_sock) {
                        const bool mid = s_responding || turn_live(s_turn);
                        s_gen++;
                        ws::close(s_sock);
                        s_sock = nullptr;
                        s_ready = false;
                        s_responding = s_pending_create = false;
                        s_stale_reply_until = 0;
                        s_caller_speaking = false;
                        s_cuts_owed.clear();
                        s_bot = Bot{};  // reconnect on the next turn
                        set_call_agent("");
                        if (mid && turn_live(s_turn)) post(botlink::Event::Error, s_turn, "Voice call dropped");
                    }
                    break;
                case Msg::Send:
                    if (s_sock && (m->agent.empty() || m->agent == s_bot.remote_id)) {
                        send(m->text);
                        if (m->create) response_create(m->instructions);
                    } else if (!m->agent.empty()) {
                        // The call moved to another bot or dropped: the reply is still in the bot's chat.
                        ESP_LOGW(TAG, "result for another call dropped");
                    }
                    break;
            }
            delete m;
            m = nullptr;
            if (mono_ms() - pass_at > 50) break;  // keep the mic and the speaker fed
        }
        flush_mic(false);
        drain_play();
        const int64_t quiet_limit = s_seg_started ? STALL_MS : NO_REPLY_MS;
        if (s_wait_since && !audio::playing() && mono_ms() - std::max(s_wait_since, s_last_event) > quiet_limit) {
            // Nothing from the server for a while although the turn is waiting on it: give up on the turn.
            s_wait_since = 0;
            ESP_LOGW(TAG, "no reply from the call");
            if (s_responding) send_type("response.cancel");
            send_type("input_audio_buffer.clear");
            s_responding = s_pending_create = false;
            s_drop_response = false;
            if (turn_live(s_turn)) post(botlink::Event::Error, s_turn, "No reply, try again");
        }
        if (s_sock && !s_responding && !turn_live(s_turn) && s_relays.load() == 0 &&
            mono_ms() - s_last_use > IDLE_CLOSE_MS && !holding_for(s_bot.remote_id))
            hang_up("idle");
        if (turn_live(s_turn) || s_responding) s_last_use = mono_ms();
    }
}

// ------------------------------------------------------------------ tools ---

void send_output(const std::string& agent, const std::string& call_id, const std::string& output, bool create,
                 const std::string& instr = {}) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "conversation.item.create");
    cJSON* item = cJSON_AddObjectToObject(o, "item");
    cJSON_AddStringToObject(item, "type", "function_call_output");
    cJSON_AddStringToObject(item, "call_id", call_id.c_str());
    cJSON_AddStringToObject(item, "output", output.c_str());
    Msg* m = new Msg{Msg::Send};
    m->text = print(o);
    m->create = create;
    m->instructions = instr;
    m->agent = agent;
    enqueue(m, 1000);
}

struct Relay {
    std::string request;
    Bot bot;
};

// VoiceCallHarnessTool for this call. Takes ownership of input. On Ok, *output is the tool's output (JSON) and
// *kind the harness outcome.
grokbot::Err harness_tool(const ToolJob& j, const std::string& name, cJSON* input, std::string* output,
                          std::string* kind) {
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "agentId", j.bot.remote_id.c_str());
    cJSON_AddStringToObject(req, "callId", j.harness_call.c_str());
    cJSON_AddStringToObject(req, "name", name.c_str());
    cJSON_AddItemToObject(req, "input", cJSON_IsObject(input) ? input : (cJSON_Delete(input), cJSON_CreateObject()));
    cJSON* line = cJSON_AddObjectToObject(req, "line");
    cJSON_AddBoolToObject(line, "theyJustTalked", true);
    cJSON_AddBoolToObject(line, "newsOwed", false);
    cJSON_AddBoolToObject(line, "receiptOwed", false);
    cJSON_AddBoolToObject(line, "alreadySpokeThisTurn", false);
    void* res = nullptr;
    grokbot::Err e = grokbot::voice_harness("VoiceCallHarnessTool", print(req), &res);
    if (e != grokbot::Err::Ok) return e;
    const cJSON* o = cJSON_GetObjectItemCaseSensitive((cJSON*)res, "output");
    char* t = o ? cJSON_PrintUnformatted(o) : nullptr;
    *output = t ? t : "";
    cJSON_free(t);
    *kind = jstr((cJSON*)res, "kind");
    cJSON_Delete((cJSON*)res);
    return e;
}

// The bots' read positions for the watch task, per agent, with the entries already passed on.
struct Watch {
    grokbot::Cursor cur;
    std::vector<std::string> seen;
    std::vector<grokbot::BotMessage> held;  // read but not said yet (page left, call gone): passed on next time
};
std::mutex s_watch_mu;
std::vector<std::pair<std::string, Watch>> s_watch;

Watch& watch_of(const std::string& agent) {  // s_watch_mu held
    for (auto& w : s_watch)
        if (w.first == agent) return w.second;
    s_watch.push_back({agent, Watch{}});
    return s_watch.back().second;
}

// Marks the end of the bot's chat before a task goes out, so the watch task doesn't miss a quick reply.
void watch_prime(const Bot& b) {
    std::lock_guard<std::mutex> lk(s_watch_mu);
    Watch& w = watch_of(b.remote_id);
    if (w.cur.seq) return;
    std::vector<grokbot::BotMessage> none;
    grokbot::poll_messages(b.remote_id, b.session_id, &w.cur, &none);
}

void tool_task(void*) {
    for (;;) {
        ToolJob* raw = nullptr;
        if (xQueueReceive(s_tool_q, &raw, portMAX_DELAY) != pdTRUE || !raw) continue;
        std::unique_ptr<ToolJob> j(raw);
        if (j->name == "send_task") {
            cJSON* a = cJSON_Parse(j->args.c_str());
            std::string request = a ? jstr(a, "request") : "";
            if (request.empty() && a) request = jstr(a, "task");
            cJSON_Delete(a);
            std::string out, instr;
            {
                std::lock_guard<std::mutex> lk(s_session_mu);
                out = s_session.receipt_output;
                instr = s_session.receipt_instructions;
            }
            if (request.empty()) {
                send_output(j->bot.remote_id, j->call_id, "{\"error\":\"missing request\"}", true);
                continue;
            }
            // The receipt first, so the call keeps talking (like the app).
            send_output(j->bot.remote_id, j->call_id, out.empty() ? "{\"status\":\"sent\"}" : out, true, instr);
            // Like the app: the harness relays the job to the bot, tied to this call, and the bot answers on the
            // call's channel whenever its work lands (the watch task passes that on).
            watch_prime(j->bot);
            cJSON* input = cJSON_CreateObject();
            cJSON_AddStringToObject(input, "request", request.c_str());
            std::string output, kind;
            grokbot::Err e = harness_tool(*j, "send_task", input, &output, &kind);
            cJSON* o = e == grokbot::Err::Ok ? cJSON_Parse(output.c_str()) : nullptr;
            const std::string relay = jstr(o, "relay");
            cJSON_Delete(o);
            if (relay == "accepted") {
                ESP_LOGI(TAG, "task relayed to %s on this call", j->bot.name.c_str());
                ext::on_task_relayed();
                std::lock_guard<std::mutex> lk(s_owed_mu);
                s_owed.push_back({j->bot.remote_id, j->bot.session_id, "voice:" + j->harness_call, mono_ms()});
                continue;
            }
            // Not relayed (refused, unreachable, an older service): send it as a chat message and follow that turn.
            ESP_LOGW(TAG, "harness relay %s (%s): sending the task to the chat",
                     e == grokbot::Err::Ok ? (relay.empty() ? kind.c_str() : relay.c_str()) : grokbot::err_str(e),
                     j->bot.name.c_str());
            Relay* r = new Relay{request, j->bot};
            s_relays++;
            if (xQueueSend(s_relay_q, &r, 0) != pdTRUE) {
                s_relays--;
                delete r;
                ESP_LOGW(TAG, "relay queue full: task dropped");
            }
            continue;
        }
        if (j->name == "end_the_call") continue;  // nothing to answer: the call hangs up after this response
        // Everything else is served by the harness.
        std::string output, kind;
        grokbot::Err e = harness_tool(*j, j->name, cJSON_Parse(j->args.c_str()), &output, &kind);
        if (e == grokbot::Err::Ok) ESP_LOGI(TAG, "harness %s -> %s", j->name.c_str(), kind.c_str());
        else ESP_LOGW(TAG, "harness %s failed: %s", j->name.c_str(), grokbot::err_str(e));
        if (e != grokbot::Err::Ok || output.empty()) output = "{\"error\":\"tool unavailable\"}";
        send_output(j->bot.remote_id, j->call_id, output, true);
    }
}

void async_update(const std::string& agent, const std::string& text) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "async_update.add");
    std::string id = "written-turn-" + util::uuid4();
    cJSON_AddStringToObject(o, "event_id", id.c_str());
    cJSON* au = cJSON_AddObjectToObject(o, "async_update");
    cJSON_AddStringToObject(au, "topic", "work_landed");
    cJSON* payload = cJSON_AddArrayToObject(au, "payload");
    cJSON* p = cJSON_CreateObject();
    cJSON* msg = cJSON_AddObjectToObject(p, "message");
    cJSON_AddStringToObject(msg, "type", "text");
    std::string t = text.size() > ASYNC_CHAR_LIMIT ? text.substr(0, ASYNC_CHAR_LIMIT) : text;
    cJSON_AddStringToObject(msg, "content", t.c_str());
    cJSON_AddNumberToObject(p, "timestampMs", (double)(esp_timer_get_time() / 1000));
    cJSON_AddItemToArray(payload, p);
    Msg* m = new Msg{Msg::Send};
    m->text = print(o);
    m->agent = agent;
    enqueue(m, 1000);
}

// Work the bot handed to another bot comes back later, in a turn of its own ("I asked Doctor, I'll tell you"). Keep
// reading the bot's chat for a while after a task and pass each new message to the call, while the call is up with
// that bot and no other task is waiting. (The relay count keeps the call open meanwhile.)
void follow(const Bot& bot, grokbot::Cursor cur) {
    const int64_t until = mono_ms() + FOLLOW_MS;
    std::vector<grokbot::BotMessage> msgs;
    if (!cur.seq) grokbot::poll_messages(bot.remote_id, bot.session_id, &cur, &msgs);  // start from the end
    while (mono_ms() < until && call_agent() == bot.remote_id && !uxQueueMessagesWaiting(s_relay_q)) {
        vTaskDelay(pdMS_TO_TICKS(FOLLOW_POLL_MS));
        if (call_agent() != bot.remote_id || uxQueueMessagesWaiting(s_relay_q)) break;
        msgs.clear();
        if (grokbot::poll_messages(bot.remote_id, bot.session_id, &cur, &msgs) != grokbot::Err::Ok) continue;
        for (const auto& m : msgs) {
            ESP_LOGI(TAG, "later from %s: %.120s", bot.name.c_str(), m.text.c_str());
            async_update(bot.remote_id, m.text);
        }
    }
}

void relay_task(void*) {
    for (;;) {
        Relay* raw = nullptr;
        if (xQueueReceive(s_relay_q, &raw, portMAX_DELAY) != pdTRUE || !raw) continue;
        std::unique_ptr<Relay> r(raw);
        struct Entry {
            std::string id, text;
        };
        std::vector<Entry> replies;
        grokbot::TurnCallbacks cb;
        cb.prompt = [&](std::string* text) {
            *text = r->request;
            return grokbot::Prompt::Ready;
        };
        cb.on_message = [&](const std::string& id, const std::string& text) {
            for (auto& e : replies)
                if (e.id == id) {
                    e.text = text;
                    return;
                }
            replies.push_back({id, text});
        };
        cb.cancelled = [] { return false; };
        std::string detail;
        const int64_t t0 = mono_ms();
        grokbot::Cursor cur;
        grokbot::Err e = grokbot::run_turn(r->bot.remote_id, r->bot.session_id, cb, &detail, &cur);
        std::string all;
        for (const auto& x : replies) {
            if (!all.empty()) all += "\n";
            all += x.text;
        }
        ESP_LOGI(TAG, "task done (%s, %lld ms): %.120s", grokbot::err_str(e), (long long)(mono_ms() - t0), all.c_str());
        if (all.empty()) all = e == grokbot::Err::Ok ? "Done." : std::string("The task failed: ") + grokbot::err_str(e);
        async_update(r->bot.remote_id, all);
        if (e == grokbot::Err::Ok) follow(r->bot, cur);
        s_relays--;
    }
}

void requeue_unspoken() {
    std::string agent;
    std::vector<grokbot::BotMessage> msgs;
    {
        std::lock_guard<std::mutex> lk(s_owed_mu);
        agent.swap(s_unspoken_agent);
        msgs.swap(s_unspoken);
        if (!msgs.empty() && std::find(s_news.begin(), s_news.end(), agent) == s_news.end()) s_news.push_back(agent);
    }
    if (msgs.empty()) return;
    ESP_LOGI(TAG, "hung up before %s said %u answer(s): kept for its next call", agent.c_str(), (unsigned)msgs.size());
    std::lock_guard<std::mutex> lk(s_watch_mu);
    Watch& w = watch_of(agent);
    w.held.insert(w.held.begin(), msgs.begin(), msgs.end());
}

// Checks, without passing anything on, whether bots owing work to an earlier call have answered on its channel
// while no call with them is up (another bot's call, or none): they get a dot on their page (news()).
void peek_others(const std::string& current) {
    struct Peek {
        std::string agent, session;
        std::vector<std::string> channels;
    };
    std::vector<Peek> peeks;
    {
        std::lock_guard<std::mutex> lk(s_owed_mu);
        for (const auto& o : s_owed) {
            if (o.agent == current || std::find(s_news.begin(), s_news.end(), o.agent) != s_news.end()) continue;
            auto it = std::find_if(peeks.begin(), peeks.end(), [&](const Peek& p) { return p.agent == o.agent; });
            if (it == peeks.end()) it = peeks.insert(peeks.end(), Peek{o.agent, o.session, {}});
            it->channels.push_back(o.channel);
        }
    }
    for (const auto& p : peeks) {
        grokbot::Cursor cur;
        std::vector<std::string> seen;
        {
            std::lock_guard<std::mutex> lk(s_watch_mu);
            Watch& w = watch_of(p.agent);
            cur = w.cur;
            seen = w.seen;
        }
        std::vector<grokbot::BotMessage> msgs;
        const uint64_t from = cur.seq;
        const grokbot::Err e = cur.seq ? grokbot::poll_messages(p.agent, p.session, &cur, &msgs) : grokbot::Err::Ok;
        if (!from || e != grokbot::Err::Ok) continue;
        for (const auto& m : msgs) {
            if (std::find(p.channels.begin(), p.channels.end(), m.channel) == p.channels.end() ||
                std::find(seen.begin(), seen.end(), m.id) != seen.end())
                continue;
            ESP_LOGI(TAG, "an answer is waiting from %s: %.80s", p.agent.c_str(), m.text.c_str());
            std::lock_guard<std::mutex> lk(s_owed_mu);
            if (std::find(s_news.begin(), s_news.end(), p.agent) == s_news.end()) s_news.push_back(p.agent);
            break;
        }
    }
}

// Passes on what the bot says on the channels of the calls it owes work to (the app forwards those messages for as
// long as the caller is on the line). Reads that bot's chat while a call is up with it; what landed while no call was
// up comes through as soon as the next one starts (connect() wakes this task), and peek_others() marks it meanwhile.
void watch_task(void*) {
    constexpr int PEEK_EVERY = 4;  // polls (16 s)
    for (int n = 0;; n++) {
        xSemaphoreTake(s_watch_wake, pdMS_TO_TICKS(WATCH_POLL_MS));
        // Pass on only for the bot on the open call whose page is shown; otherwise peek_others() marks it.
        std::string agent = call_agent();
        std::vector<std::string> channels;
        std::string session;
        {
            std::lock_guard<std::mutex> lk(s_owed_mu);
            const int64_t now = mono_ms();
            s_owed.erase(std::remove_if(s_owed.begin(), s_owed.end(), [&](const Owed& o) { return now - o.at > OWED_MS; }),
                         s_owed.end());
            // Past OWED_MS the next call no longer passes it on (the answer stays in the chat): no dot either.
            s_news.erase(std::remove_if(s_news.begin(), s_news.end(),
                                        [](const std::string& a) {
                                            return std::none_of(s_owed.begin(), s_owed.end(),
                                                                [&](const Owed& o) { return o.agent == a; });
                                        }),
                         s_news.end());
            if (agent != s_viewing) agent.clear();
            for (const auto& o : s_owed)
                if (!agent.empty() && o.agent == agent) {
                    channels.push_back(o.channel);
                    session = o.session;
                }
        }
        // Other bots' answers: only while Grok Bot is the assistant on the screen and no call is up. Each look reads a
        // bot's chat (200 to 340 KB for its last 20 rows), and it went on every 16 s through the calls of every
        // other assistant: at -88 dBm that is a good part of what the link carries, and its buffer, asked for in
        // the middle of another assistant's memory, is what left ChatGPT's sphere without room (2026-12-02). Its
        // dots show on Grok Bot's pages only, so nothing is lost: the first look comes with the first poll after
        // coming back.
        static bool peeking = false;
        const bool may_peek = call_agent().empty() && strcmp(provider::active().id(), "grok") == 0;
        if (may_peek && (!peeking || n % PEEK_EVERY == 0)) peek_others(agent);
        peeking = may_peek;
        if (channels.empty()) continue;
        std::vector<grokbot::BotMessage> msgs, fresh;
        {
            std::lock_guard<std::mutex> lk(s_watch_mu);
            Watch& w = watch_of(agent);
            if (grokbot::poll_messages(agent, session, &w.cur, &msgs) != grokbot::Err::Ok) continue;
            fresh.swap(w.held);  // held back earlier: first
            for (auto& m : msgs) {
                if (std::find(channels.begin(), channels.end(), m.channel) == channels.end()) continue;
                if (std::find(w.seen.begin(), w.seen.end(), m.id) != w.seen.end()) continue;
                w.seen.push_back(m.id);
                if (w.seen.size() > 40) w.seen.erase(w.seen.begin());
                fresh.push_back(std::move(m));
            }
        }
        bool passed = false, held = false;
        for (size_t i = 0; i < fresh.size(); i++) {
            const grokbot::BotMessage& m = fresh[i];
            {
                std::lock_guard<std::mutex> lk(s_owed_mu);
                if (call_agent() != agent || s_viewing != agent) {
                    // The call went away or its page was left: hold the rest for later (with a dot).
                    if (std::find(s_news.begin(), s_news.end(), agent) == s_news.end()) s_news.push_back(agent);
                    std::lock_guard<std::mutex> wl(s_watch_mu);
                    Watch& w = watch_of(agent);
                    w.held.insert(w.held.begin(), fresh.begin() + i, fresh.end());
                    held = true;
                    break;
                }
                for (auto& o : s_owed)
                    if (o.channel == m.channel) o.at = mono_ms();
            }
            ESP_LOGI(TAG, "work landed (%s): %.120s", m.channel.c_str(), m.text.c_str());
            async_update(agent, m.text);
            passed = true;
            std::lock_guard<std::mutex> lk(s_owed_mu);
            if (s_unspoken_agent != agent) s_unspoken.clear();
            s_unspoken_agent = agent;
            s_unspoken.push_back(m);
        }
        if (passed && !held) {
            std::lock_guard<std::mutex> lk(s_owed_mu);
            drop_news(agent);
        }
    }
}

}  // namespace

// ------------------------------------------------------------------- API ---

void init(const Hooks& h) {
    s_h = h;
    if (s_q) return;
    s_q = xQueueCreate(64, sizeof(Msg*));
    s_tool_q = xQueueCreate(8, sizeof(ToolJob*));
    s_relay_q = xQueueCreate(4, sizeof(void*));
    s_mic.reserve(SEND_MIN * 2);
    s_mint_q = xQueueCreate(1, sizeof(uint8_t));
    s_mint_done = xSemaphoreCreateBinary();
    // The key request on core 0: it and the bot's request go side by side (connect), each a TLS handshake of some
    // 0.7 s of arithmetic. Both on core 1 they took turns there, above the screen's task, which stood still for
    // half a second after a tap; one on each core, a call is up 0.5 s sooner on the bot pages and the screen keeps
    // more of its core (doc/testing.md, "Profiling on the board").
    xTaskCreatePinnedToCoreWithCaps(mint_task, "vc_mint", 10 * 1024, nullptr, 5, nullptr, 0, STACK_CAPS);
    xTaskCreatePinnedToCoreWithCaps(call_task, "vc_call", 10 * 1024, nullptr, 5, nullptr, 1, STACK_CAPS);
    xTaskCreatePinnedToCoreWithCaps(tool_task, "vc_tool", 8 * 1024, nullptr, 4, nullptr, 1, STACK_CAPS);
    xTaskCreatePinnedToCoreWithCaps(relay_task, "vc_relay", 10 * 1024, nullptr, 3, nullptr, 1, STACK_CAPS);
    s_watch_wake = xSemaphoreCreateBinary();
    constexpr uint32_t WATCH_STACK = 16 * 1024;
    xTaskCreatePinnedToCoreWithCaps(watch_task, "vc_watch", WATCH_STACK, nullptr, 3, nullptr, 1, STACK_CAPS);
}

std::atomic<bool> s_disabled{false};

bool usable() { return !s_disabled && grokbot::linked() && mono_ms() >= s_broken_until.load(); }

void set_disabled(bool off) { s_disabled = off; }

bool call_open() { return !call_agent().empty(); }
bool call_ready() { return s_ready.load(); }

std::vector<std::string> news() {
    std::lock_guard<std::mutex> lk(s_owed_mu);
    return s_news;
}

bool work_pending() {
    if (s_relays.load() > 0) return true;
    std::lock_guard<std::mutex> lk(s_owed_mu);
    return !s_owed.empty();
}

void set_viewing(const std::string& agent) {
    std::lock_guard<std::mutex> lk(s_owed_mu);
    if (agent == s_viewing) return;
    s_viewing = agent;
    if (s_watch_wake && std::find(s_news.begin(), s_news.end(), agent) != s_news.end()) xSemaphoreGive(s_watch_wake);
}

void start(uint32_t turn, const Bot& bot) {
    Msg* m = new Msg{Msg::Start};
    m->turn = turn;
    m->bot = bot;
    {
        // Open the mic right away so nothing is lost while the call task catches up.
        std::lock_guard<std::mutex> lk(s_mic_mu);
        s_mic.clear();
        reserve_mic();
        s_mic_on = true;
        s_mic_over = false;
        s_mic_turn = turn;
        s_mic_ms = 0;
        s_lv_floor = 0;
        s_lv_voiced = s_lv_quiet = 0;
        s_lv_speech = s_lv_ended = false;
        s_mic_captured = s_lv_end_at = s_lv_left = 0;
        s_mic_done = 0;
    }
    enqueue(m, 1000);
}

void feed(const int16_t* pcm, size_t n) {
    std::lock_guard<std::mutex> lk(s_mic_mu);
    if (!s_mic_on && !s_mic_over) return;
    const uint32_t ms = (uint32_t)(n * 1000 / RATE);
    if (s_mic_on) {
        s_mic_ms += ms;
        if (s_mic_ms <= IGNORE_MS) return;
    } else if (!over_gate(pcm, n, ms)) {
        return;
    }
    mic_add(pcm, n);
    s_mic_captured += n;
    if (s_mic.size() > PREBUF_MAX) {
        // Held too long (a call that takes ages to connect): cut the pauses before dropping anything, and then
        // drop the oldest. Dropping the oldest outright lost a question asked over the bot while the new call took
        // 12 s at -86 dBm: only the silence after it was left.
        // Both cost a pass over 10 s of audio, on the mic task: when there are no pauses left to cut (a noisy room,
        // a call that won't connect), doing it for every chunk kept that task busy until the watchdog fired. So a
        // second is dropped at a time, and the pauses are looked for again only after a while.
        const size_t before = s_mic.size();
        static int64_t squeezed_at = 0;
        if (mono_ms() - squeezed_at >= 3000) {
            squeezed_at = mono_ms();
            squeeze_silence(s_mic);
        }
        if (s_mic.size() > PREBUF_MAX) s_mic.erase(s_mic.begin(), s_mic.end() - (PREBUF_MAX - RATE));
        s_mic_done += before - s_mic.size();
    }
    if (!s_mic_on) return;  // talk-over while the bot has the turn: it only goes up

    // The puck's own end-of-speech detector, for the screen only: the server's VAD still ends the turn.
    double acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)pcm[i] * pcm[i];
    const float rms = (float)std::sqrt(acc / n);
    if (s_lv_floor <= 0) s_lv_floor = std::min(rms, 1000.0f);
    if (rms > std::max(400.0f, s_lv_floor * 3)) {
        s_lv_voiced += ms;
        s_lv_quiet = 0;
        if (s_lv_voiced >= 200) {
            s_lv_speech = true;
            s_lv_ended = false;  // talking again after a pause
        }
    } else {
        s_lv_floor = std::min(1000.0f, s_lv_floor * 0.95f + rms * 0.05f);
        if (s_lv_speech) s_lv_quiet += ms;
        else s_lv_voiced = s_lv_voiced > ms ? s_lv_voiced - ms : 0;
        if (s_lv_speech && !s_lv_ended && s_lv_quiet >= 900) {
            s_lv_ended = true;
            s_lv_voiced = 0;
            s_lv_end_at = s_mic_captured;
            const uint64_t done = s_mic_done.load();
            s_lv_left = s_lv_end_at > done ? s_lv_end_at - done : 0;
        }
    }
}

float mic_send_progress() {
    std::lock_guard<std::mutex> lk(s_mic_mu);
    if (!s_mic_on || !s_lv_ended) return -1;
    const uint64_t done = s_mic_done.load();
    const uint64_t left = s_lv_end_at > done ? s_lv_end_at - done : 0;
    if (s_lv_left < (uint64_t)RATE * 3 / 10) return 1;  // under 0.3 s to go: as good as there
    return 1.0f - (float)left / (float)s_lv_left;
}

void commit() { enqueue(new Msg{Msg::Commit}, 1000); }

std::vector<int16_t> take_mic() {
    std::lock_guard<std::mutex> lk(s_mic_mu);
    s_mic_on = s_mic_over = false;
    std::vector<int16_t> out;
    out.swap(s_mic);
    return out;
}

void cancel(uint32_t turn) {
    {
        std::lock_guard<std::mutex> lk(s_mic_mu);
        s_mic_on = s_mic_over = false;
        s_mic.clear();
        if (call_agent().empty()) std::vector<int16_t>().swap(s_mic);  // the call is down already: its buffer goes back
    }
    Msg* m = new Msg{Msg::Cancel};
    m->turn = turn;
    m->played = audio::played();  // before the app flushes the speaker
    enqueue(m, 1000);
}

void hang_up() {
    {
        // Hanging up ends the listening too. The app hangs up without cancelling the turn that listened, and the
        // mic's buffer (half a megabyte, kept for a turn that is still listening) stayed here for good: with the
        // other assistants' the same way, a megabyte was gone after a call with each, Grok Bot's calls couldn't
        // start and a reply's audio restarted the puck (2026-12-02).
        std::lock_guard<std::mutex> lk(s_mic_mu);
        s_mic_on = s_mic_over = false;
        s_mic.clear();
        std::vector<int16_t>().swap(s_over_pre);  // the talk-over's pre-roll (64 KB): nothing is over the bot now
        if (call_agent().empty()) std::vector<int16_t>().swap(s_mic);  // the call is down already
    }
    enqueue(new Msg{Msg::HangUp}, 1000);
}

}  // namespace voicecall
