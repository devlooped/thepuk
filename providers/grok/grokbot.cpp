#include "grokbot.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <algorithm>
#include <mutex>
#include <ctype.h>
#include <vector>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "httpc.h"
#include "secret.h"
#include "settings.h"
#include "util.h"

static const char* TAG = "grokbot";

namespace grokbot {
namespace {

constexpr const char* API = "https://api2.cursor.sh";
constexpr const char* CLIENT_VERSION = "1.15.1";  // the desktop app this client matches (requests, headers)
constexpr size_t MAX_FRAME = 1024 * 1024;

// Turn timing (same rules as the desktop-app reference flow).
constexpr int64_t CONNECT_WAIT_MS = 4000;    // watch open before sending, so no reply is missed
constexpr int64_t IDLE_DONE_MS = 2500;       // bot idle this long after starting → turn done
constexpr int64_t SETTLE_GRACE_MS = 600;     // after the server settles our turn, wait for trailing rows
constexpr int64_t BLIND_DONE_MS = 15000;     // no live state at all: quiet this long after a reply → done
constexpr int64_t NO_START_MS = 120000;
constexpr int64_t POLL_MS = 4000;
constexpr int64_t QUIET_POLL_MS = 1500;
constexpr int MAX_RECONNECTS = 5;

int64_t mono_ms() { return esp_timer_get_time() / 1000; }

int64_t wall_ms() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void sleep_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}

void client_headers(httpc::Request& r, const std::string& token, const std::string& team) {
    std::string ver = CLIENT_VERSION;
    r.headers = {
        {"connect-protocol-version", "1"},
        {"authorization", "Bearer " + token},
        {"x-cursor-client-type", "sand"},
        {"x-cursor-client-version", ver},
        {"x-cursor-client-source", "sand-desktop"},
        {"x-cursor-client-os", "darwin"},
        {"x-sand-box-namespace", "prod"},
        {"x-ghost-mode", "true"},
        {"x-request-id", util::uuid4()},
        {"user-agent", "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Sand/" +
                           ver + " Safari/537.36"},
    };
    if (!team.empty()) r.headers.push_back({"x-cursor-team-id", team});
}

struct Creds {
    std::string token, team;
};
// The account link, set by the login flow only and never exported (settings keys "gbtok", "gbteam"). The token is
// stored sealed (main/secret.h); one an older firmware stored plain is sealed the first time it's read. One that
// can't be opened here (another puck's, or damaged) is no token: signed out, until signing in again.
std::string stored_token() {
    const std::string stored = settings::value("gbtok");
    std::string tok;
    if (!secret::open(stored, &tok)) return std::string();
    if (!tok.empty() && !secret::sealed(stored) && secret::ready()) settings::set_value("gbtok", secret::seal(tok));
    return tok;
}
Creds creds() { return {stored_token(), settings::value("gbteam")}; }

std::mutex s_tz_mu;
std::string s_tz;  // account time zone; loaded from NVS on first use
std::mutex s_side_mu;
std::string s_side;  // sidebar_json(); loaded from NVS on first use
bool s_side_loaded = false;
bool s_tz_loaded = false;

std::string account_tz() {
    std::lock_guard<std::mutex> lk(s_tz_mu);
    if (!s_tz_loaded) {
        s_tz = settings::load_blob("acct_tz");
        s_tz_loaded = true;
    }
    return s_tz;
}

// The x-cursor-timezone value for typed messages: the app leaves it out when the zone is UTC.
std::string message_tz() {
    std::string z = account_tz();
    if (z.empty()) z = settings::iana_tz();  // the old setup-page preset, if one was picked
    return z == "UTC" || z == "Etc/UTC" ? std::string() : z;
}

// Unary Connect/JSON RPC. Takes ownership of body. *out is set on HTTP 200 with a JSON object.
// timezone: IANA zone for x-cursor-timezone ("" = none).
Err rpc(const Creds& c, const char* service, const char* method, cJSON* body, cJSON** out, int timeout_ms = 20000,
        const char* timezone = "") {
    *out = nullptr;
    httpc::Request r;
    r.method = "POST";
    r.url = std::string(API) + "/aiserver.v1." + service + "/" + method;
    r.timeout_ms = timeout_ms;
    client_headers(r, c.token, c.team);
    r.headers.push_back({"content-type", "application/json"});
    if (timezone && *timezone) r.headers.push_back({"x-cursor-timezone", timezone});
    char* txt = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    r.body = txt ? txt : "{}";
    cJSON_free(txt);
    std::string resp;
    int st = httpc::fetch(r, &resp, nullptr, 4 * 1024 * 1024);
    if (st == 401 || st == 403) return Err::Unauthorized;
    if (st < 0) return Err::Network;
    if (st != 200) {
        ESP_LOGW(TAG, "%s/%s -> HTTP %d", service, method, st);
        return Err::Failed;
    }
    cJSON* j = cJSON_Parse(resp.c_str());
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return Err::Protocol;
    }
    *out = j;
    return Err::Ok;
}

std::string jstr(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}
bool jbool(const cJSON* o, const char* k) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, k)); }

// Protobuf-JSON uint64 values arrive as strings (or numbers from lenient encoders).
uint64_t ju64(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsString(v) && v->valuestring) return strtoull(v->valuestring, nullptr, 10);
    if (cJSON_IsNumber(v) && v->valuedouble > 0) return (uint64_t)v->valuedouble;
    return 0;
}
uint64_t entry_seq(const cJSON* e) {
    uint64_t u = ju64(e, "updatedSeq");
    return u ? u : ju64(e, "seq");
}

bool is_room(const cJSON* kind) {
    if (cJSON_IsNumber(kind)) return kind->valueint == 2;
    if (!cJSON_IsString(kind) || !kind->valuestring) return false;
    return !strcmp(kind->valuestring, "2") || !strcmp(kind->valuestring, "ROOM") ||
           !strcmp(kind->valuestring, "GROK_BOT_AGENT_KIND_ROOM");
}

bool delivery_ok(const cJSON* d) {
    if (cJSON_IsNumber(d)) return d->valueint >= 1 && d->valueint <= 3;
    if (!cJSON_IsString(d) || !d->valuestring) return false;
    const char* s = d->valuestring;
    if (!strcmp(s, "1") || !strcmp(s, "2") || !strcmp(s, "3")) return true;
    size_t n = strlen(s);
    auto ends = [&](const char* suf) { size_t m = strlen(suf); return n >= m && !strcmp(s + n - m, suf); };
    return ends("ACCEPTED_BOX") || ends("TEMPORAL") || ends("DUPLICATE");
}

// ---------------------------------------------------------------------------------------------------------------
// One turn: watch the bot's transcript, send the user's text, follow the reply until the bot goes idle.

struct Turn {
    Creds c;
    std::string agent, session, text, message_id;
    const TurnCallbacks* cb = nullptr;

    // cursor
    bool have_cursor = false;
    uint32_t generation = 0;
    uint64_t after_seq = 0;

    // state
    bool connected = false, sent = false, started = false, replied = false;
    bool have_live = false, running = false;
    int64_t t0 = 0, sent_at = 0, last_activity = 0, last_poll = 0, last_tick = 0;
    std::string activity;
    std::string turn_id;      // requestId of our prompt's transcript entry
    int64_t settled_at = 0;   // server reported our turn settled
    enum { Running, Done, Error } finished = Running;
    Err err = Err::Ok;
    std::string detail;
    bool stream_ended = false;
    bool catching_up = false;  // reading rows after the turn settled: only replies to our prompt count
    std::string buf;

    void fail(Err e, const std::string& d = "") {
        finished = Error;
        err = e;
        detail = d;
    }

    void set_activity(const std::string& a) {
        if (a == activity) return;
        activity = a;
        if (cb->on_activity) cb->on_activity(a);
    }

    void apply_live(bool run, const std::string& kind) {
        have_live = true;
        if (run) started = true;
        if (run != running || run) last_activity = mono_ms();
        running = run;
        set_activity(run ? (kind.empty() ? "working" : kind) : "");
    }

    void apply_live_json(const cJSON* live) {
        bool run = jbool(live, "isRunning") || jbool(live, "isComposingMessage") || jbool(live, "isRetrying") ||
                   jbool(live, "hasRunningSubagents");
        const cJSON* act = cJSON_GetObjectItemCaseSensitive(live, "activity");
        // "detail" is the bot's own status line ("is checking the local time"); "kind" is thinking/tool/...
        std::string a = act ? jstr(act, "detail") : "";
        if (a.empty() && act) a = jstr(act, "kind");
        apply_live(run, a);
        // The server settles each turn explicitly; finish shortly after (reply rows can trail by a few ms).
        const cJSON* st = cJSON_GetObjectItemCaseSensitive(live, "lastTurnSettlement");
        if (sent && !turn_id.empty() && cJSON_IsObject(st) && jstr(st, "turnId") == turn_id && !settled_at) {
            settled_at = mono_ms();
            std::string outcome = jstr(st, "outcome");
            if (!outcome.empty() && outcome != "success") ESP_LOGW(TAG, "turn outcome: %s", outcome.c_str());
            if (!outcome.empty() && outcome != "success" && !replied) fail(Err::Failed, outcome);
        }
    }

    Err tail() {
        cJSON* b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "agentId", agent.c_str());
        cJSON_AddStringToObject(b, "sessionId", session.c_str());
        cJSON_AddNumberToObject(b, "limit", 1);
        cJSON* out;
        Err e = rpc(c, "GrokBotService", "ListGrokBotTranscriptEntries", b, &out);
        if (e != Err::Ok) return e;
        generation = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(out, "generation"));
        after_seq = 0;
        const cJSON* row;
        cJSON_ArrayForEach(row, cJSON_GetObjectItemCaseSensitive(out, "entries")) {
            uint64_t s = entry_seq(row);
            if (s > after_seq) after_seq = s;
        }
        cJSON_Delete(out);
        have_cursor = true;
        ESP_LOGD(TAG, "tail gen=%u seq=%llu (%lld ms)", (unsigned)generation, (unsigned long long)after_seq,
                 (long long)(mono_ms() - t0));
        return Err::Ok;
    }

    // The server can settle a turn a moment before the last reply row reaches the watch (seen: the final answer
    // created ~0.3 s before the settlement and never streamed). Read the newest rows once to pick up such replies.
    void catch_up() {
        cJSON* b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "agentId", agent.c_str());
        cJSON_AddStringToObject(b, "sessionId", session.c_str());
        cJSON_AddNumberToObject(b, "limit", 10);
        cJSON* out;
        if (rpc(c, "GrokBotService", "ListGrokBotTranscriptEntries", b, &out) != Err::Ok) return;
        if ((uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(out, "generation")) == generation) {
            std::vector<std::pair<uint64_t, const cJSON*>> rows;
            const cJSON* e;
            cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(out, "entries")) {
                const uint64_t s = entry_seq(e);
                if (s > after_seq) rows.push_back({s, e});
            }
            std::sort(rows.begin(), rows.end(),
                      [](const std::pair<uint64_t, const cJSON*>& x, const std::pair<uint64_t, const cJSON*>& y) {
                          return x.first < y.first;
                      });
            catching_up = true;
            for (const auto& r : rows) {
                after_seq = r.first;
                on_entry(r.second, false);
            }
            catching_up = false;
            if (!rows.empty()) ESP_LOGI(TAG, "caught up %u rows after the turn settled", (unsigned)rows.size());
        }
        cJSON_Delete(out);
    }

    void send() {
        sent = true;  // never retried, even on failure: a duplicate prompt would cost the user a second bot turn
        sent_at = last_activity = mono_ms();
        cJSON* b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "agentId", agent.c_str());
        cJSON_AddStringToObject(b, "text", text.c_str());
        cJSON_AddStringToObject(b, "sessionId", session.c_str());
        cJSON_AddStringToObject(b, "messageId", message_id.c_str());
        cJSON_AddItemToObject(b, "attachmentPaths", cJSON_CreateArray());
        cJSON_AddItemToObject(b, "attachmentNames", cJSON_CreateArray());
        cJSON_AddStringToObject(b, "sentAtMs", std::to_string(wall_ms()).c_str());
        cJSON_AddBoolToObject(b, "isFork", false);
        cJSON_AddNumberToObject(b, "source", 1);      // GrokBotClientSurface.DESKTOP
        cJSON_AddNumberToObject(b, "initiator", 1);   // GrokBotUserMessageInitiator.USER
        cJSON_AddNumberToObject(b, "sendSource", 1);  // GrokBotSendSource.CHAT
        const std::string lang = cb->language ? cb->language() : "";
        if (!lang.empty()) cJSON_AddStringToObject(b, "language", lang.c_str());
        cJSON* out;
        // Like the app: the device time zone rides along with each prompt (the bot's sense of "now").
        Err e = rpc(c, "GrokBotService", "SendGrokBotUserMessage", b, &out, 20000, message_tz().c_str());
        if (e != Err::Ok) {
            fail(e, "send");
            return;
        }
        bool ok = delivery_ok(cJSON_GetObjectItemCaseSensitive(out, "delivery"));
        cJSON_Delete(out);
        if (!ok) fail(Err::Refused, "message not accepted");
        else ESP_LOGI(TAG, "sent to %s", agent.c_str());
    }

    // Only a backup to the watch stream, which carries the same state: the app no longer calls ListGrokBotAgentStatuses
    // (gone by 1.13.1), and once the service stops answering it a failed poll changes nothing.
    void poll_status() {
        cJSON* b = cJSON_CreateObject();
        cJSON* ids = cJSON_AddArrayToObject(b, "agentIds");
        cJSON_AddItemToArray(ids, cJSON_CreateString(agent.c_str()));
        cJSON* out;
        Err e = rpc(c, "GrokBotService", "ListGrokBotAgentStatuses", b, &out, 10000);
        if (e == Err::Unauthorized) fail(e);
        if (e != Err::Ok) return;
        const cJSON* st;
        cJSON_ArrayForEach(st, cJSON_GetObjectItemCaseSensitive(out, "statuses")) {
            if (jstr(st, "agentId") != agent) continue;
            const cJSON* live = cJSON_GetObjectItemCaseSensitive(st, "live");
            if (cJSON_IsObject(live) && jstr(live, "sessionId") == session) apply_live_json(live);
            else apply_live(jbool(st, "isRunning"), "");
            break;
        }
        cJSON_Delete(out);
    }

    void try_send() {
        Prompt p = cb->prompt ? cb->prompt(&text) : Prompt::Abort;
        if (p == Prompt::Ready && text.empty()) p = Prompt::Abort;
        if (p == Prompt::Abort) fail(Err::Cancelled);
        else if (p == Prompt::Ready) send();
    }

    // Timers. Returns false to stop the watch request.
    bool tick() {
        int64_t now = mono_ms();
        last_tick = now;
        if (cb->cancelled && cb->cancelled()) {
            fail(Err::Cancelled);
            return false;
        }
        if (!sent) {
            if (connected || now - t0 >= CONNECT_WAIT_MS) try_send();
            return finished == Running;
        }
        if (finished != Running) return false;
        if (now - last_activity > QUIET_POLL_MS && now - last_poll >= POLL_MS) {
            last_poll = now;
            poll_status();
            if (finished != Running) return false;
            now = mono_ms();
        }
        int64_t quiet = now - last_activity;
        if (settled_at && now - settled_at >= SETTLE_GRACE_MS) finished = Done;
        else if (have_live && !running && started && quiet >= IDLE_DONE_MS) finished = Done;
        else if (!have_live && replied && quiet >= BLIND_DONE_MS) finished = Done;
        else if (!started && now - sent_at > NO_START_MS) fail(Err::NoResponse);
        return finished == Running;
    }

    void on_entry(const cJSON* e, bool replay) {
        (void)replay;
        if (!sent) return;  // tail of an earlier turn
        last_activity = mono_ms();
        std::string b64 = jstr(e, "body");
        std::string raw;
        if (b64.empty() || !util::base64_decode(b64, &raw)) return;
        cJSON* body = cJSON_ParseWithLength(raw.data(), raw.size());
        if (!cJSON_IsObject(body)) {
            cJSON_Delete(body);
            return;
        }
        // Our prompt's entry carries the turn id the server later settles.
        if (jstr(body, "kind") == "message" && jstr(body, "role") == "user" &&
            (jstr(body, "clientNonce") == message_id || jstr(body, "content") == text))
            turn_id = jstr(body, "requestId");
        const cJSON* msg = cJSON_GetObjectItemCaseSensitive(body, "message");
        const bool ours = !catching_up || (!turn_id.empty() && jstr(body, "requestId") == turn_id);
        if (ours && jstr(body, "kind") == "send-message" && cJSON_IsObject(msg) && jstr(msg, "type") == "text") {
            const cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
            std::string id = jstr(e, "entryId");
            if (id.empty()) id = jstr(body, "id");
            // Our own prompt is not expected here (different entry kind), but never read it back to the user.
            if (cJSON_IsString(content) && id != message_id && jstr(body, "id") != message_id &&
                text != content->valuestring) {
                replied = started = true;
                if (cb->on_message) cb->on_message(id, content->valuestring);
            }
        }
        cJSON_Delete(body);
    }

    bool on_frame(uint8_t flags, const char* data, size_t len) {
        if (flags & 1) {
            fail(Err::Protocol, "compressed frame");
            return false;
        }
        cJSON* f = cJSON_ParseWithLength(data, len);
        if (!cJSON_IsObject(f)) {
            cJSON_Delete(f);
            fail(Err::Protocol, "bad frame");
            return false;
        }
        if (flags & 2) {  // end of stream
            const cJSON* error = cJSON_GetObjectItemCaseSensitive(f, "error");
            if (cJSON_IsObject(error)) {
                std::string code = jstr(error, "code");
                ESP_LOGW(TAG, "watch ended: %s", code.c_str());
                if (code == "unauthenticated" || code == "permission_denied") fail(Err::Unauthorized, code);
            }
            stream_ended = true;
            cJSON_Delete(f);
            return false;
        }
        auto mine = [&](const cJSON* o) {
            return cJSON_IsObject(o) && jstr(o, "agentId") == agent && jstr(o, "sessionId") == session;
        };
        if (cJSON_GetObjectItemCaseSensitive(f, "connected")) connected = true;

        const cJSON* rows = cJSON_GetObjectItemCaseSensitive(f, "rows");
        if (mine(rows)) {
            const cJSON* gen = cJSON_GetObjectItemCaseSensitive(rows, "generation");
            uint32_t g = cJSON_IsNumber(gen) ? (uint32_t)gen->valuedouble : 0;
            if (g != generation) {
                generation = g;
                after_seq = 0;
            }
            struct Op {
                const cJSON* e;
                bool del;
                uint64_t seq;
            };
            std::vector<Op> ops;
            const cJSON* e;
            cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(rows, "entries")) ops.push_back({e, false, entry_seq(e)});
            cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(rows, "deletes")) ops.push_back({e, true, entry_seq(e)});
            std::stable_sort(ops.begin(), ops.end(), [](const Op& a, const Op& b) { return a.seq < b.seq; });
            bool replay = jbool(rows, "replay");
            for (const Op& op : ops) {
                if (op.seq <= after_seq) continue;
                after_seq = op.seq;
                if (!op.del) on_entry(op.e, replay);
                if (finished != Running) break;
            }
        }
        const cJSON* cleared = cJSON_GetObjectItemCaseSensitive(f, "cleared");
        if (mine(cleared)) {
            generation = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cleared, "newGeneration"));
            after_seq = 0;
        }
        if (mine(cJSON_GetObjectItemCaseSensitive(f, "cursorTooOld"))) {
            have_cursor = false;  // re-tail on reconnect
            stream_ended = true;
            cJSON_Delete(f);
            return false;
        }
        const cJSON* tf = cJSON_GetObjectItemCaseSensitive(f, "turnFailed");
        if (sent && mine(tf)) fail(Err::Failed, jstr(tf, "summary").substr(0, 200));

        const cJSON* as = cJSON_GetObjectItemCaseSensitive(f, "agentState");
        if (sent && cJSON_IsObject(as)) {
            const cJSON* live;
            cJSON_ArrayForEach(live, cJSON_GetObjectItemCaseSensitive(as, "live")) {
                if (mine(live)) {
                    apply_live_json(live);
                    break;
                }
            }
        }
        const cJSON* ca = cJSON_GetObjectItemCaseSensitive(f, "computerActions");
        if (sent && cJSON_IsObject(ca)) {
            const cJSON* a;
            cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(ca, "actions")) {
                if (jstr(a, "agentId") == agent) {
                    last_activity = mono_ms();
                    set_activity("computer");
                    break;
                }
            }
        }
        cJSON_Delete(f);
        return finished == Running;
    }

    bool on_data(const httpc::Response& resp, const char* d, size_t n) {
        if (resp.status != 200) return true;  // error body, handled after perform
        if (buf.empty() && !connected) ESP_LOGD(TAG, "watch data (%lld ms)", (long long)(mono_ms() - t0));
        if (resp.content_type.compare(0, 24, "application/connect+json") != 0) {
            fail(Err::Protocol, "unexpected content-type");
            return false;
        }
        buf.append(d, n);
        while (buf.size() >= 5) {
            const uint8_t* p = (const uint8_t*)buf.data();
            size_t len = ((size_t)p[1] << 24) | ((size_t)p[2] << 16) | ((size_t)p[3] << 8) | p[4];
            if (len > MAX_FRAME) {
                fail(Err::Protocol, "frame too large");
                return false;
            }
            if (buf.size() < 5 + len) break;
            bool go = on_frame(p[0], buf.data() + 5, len);
            buf.erase(0, 5 + len);
            if (!go) return false;
        }
        // Heartbeats can keep the stream busy enough that on_idle never fires; run timers here too.
        if (mono_ms() - last_tick >= 200) return tick();
        return true;
    }

    Err watch_once(int* http_status) {
        httpc::Request r;
        r.method = "POST";
        r.url = std::string(API) + "/aiserver.v1.GrokBotService/WatchGrokBotTranscripts";
        r.timeout_ms = 20000;
        client_headers(r, c.token, c.team);
        r.headers.push_back({"content-type", "application/connect+json"});
        r.headers.push_back({"accept", "application/connect+json"});
        r.headers.push_back({"connect-accept-encoding", "identity"});

        cJSON* b = cJSON_CreateObject();
        cJSON* cursors = cJSON_AddArrayToObject(b, "cursors");
        cJSON* cur = cJSON_CreateObject();
        cJSON_AddStringToObject(cur, "agentId", agent.c_str());
        cJSON_AddStringToObject(cur, "sessionId", session.c_str());
        cJSON_AddNumberToObject(cur, "generation", generation);
        cJSON_AddStringToObject(cur, "afterUpdatedSeq", std::to_string(after_seq).c_str());
        cJSON_AddItemToArray(cursors, cur);
        cJSON_AddBoolToObject(b, "includeUnlistedAgents", false);
        cJSON_AddNumberToObject(b, "inlineBodyMaxBytes", 131072);
        char* txt = cJSON_PrintUnformatted(b);
        cJSON_Delete(b);
        std::string json = txt ? txt : "{}";
        cJSON_free(txt);
        uint32_t n = (uint32_t)json.size();
        r.body.reserve(5 + n);
        r.body += (char)0;
        r.body += (char)(n >> 24);
        r.body += (char)(n >> 16);
        r.body += (char)(n >> 8);
        r.body += (char)n;
        r.body += json;

        buf.clear();
        stream_ended = false;
        connected = false;
        httpc::Response resp;
        int st = httpc::perform(
            r, &resp, [&](const char* d, size_t len) { return on_data(resp, d, len); }, [&]() { return tick(); });
        *http_status = st;
        if (finished != Running) return Err::Ok;
        if (st == 401 || st == 403) return Err::Unauthorized;
        if (st != 200) return Err::Network;
        return Err::Ok;  // stream closed by the server or ended
    }
};

}  // namespace

const char* err_str(Err e) {
    switch (e) {
        case Err::Ok: return "ok";
        case Err::Unauthorized: return "Grok Bot sign-in expired";
        case Err::Refused: return "message refused";
        case Err::Failed: return "bot turn failed";
        case Err::NoResponse: return "bot did not respond";
        case Err::Network: return "network error";
        case Err::Cancelled: return "cancelled";
        case Err::Protocol: return "protocol error";
    }
    return "?";
}

bool linked() { return !stored_token().empty(); }

Login login_begin() {
    uint8_t rnd[32], hash[32];
    util::random_bytes(rnd, sizeof rnd);
    Login l;
    l.verifier = util::base64url(rnd, sizeof rnd);
    util::sha256(l.verifier.data(), l.verifier.size(), hash);
    std::string challenge = util::base64url(hash, sizeof hash);
    l.uuid = util::uuid4();
    l.url = "https://cursor.com/loginDeepControl?challenge=" + challenge + "&uuid=" + l.uuid +
            "&mode=login&redirectTarget=sand&supportsSelectedTeamLogin=true";
    return l;
}

Poll login_poll(const Login& l, Token* out) {
    httpc::Request r;
    r.url = std::string(API) + "/auth/poll?uuid=" + url_encode(l.uuid) + "&verifier=" + url_encode(l.verifier);
    r.headers = {{"content-type", "application/json"}};
    std::string body;
    int st = httpc::fetch(r, &body);
    if (st == 404) return Poll::Pending;
    if (st == 403) return Poll::Denied;
    if (st != 200) return Poll::Failed;
    cJSON* j = cJSON_Parse(body.c_str());
    std::string tok = jstr(j, "accessToken");
    std::string team;
    const cJSON* t = cJSON_GetObjectItemCaseSensitive(j, "selectedTeamId");
    if (cJSON_IsNumber(t)) team = std::to_string((long long)t->valuedouble);
    else if (cJSON_IsString(t) && t->valuestring) team = t->valuestring;
    cJSON_Delete(j);
    if (tok.empty()) return Poll::Failed;
    out->token = tok;
    out->team = team;
    return Poll::Ok;
}

void link(const Token& t) {
    settings::set_value("gbtok", secret::seal(t.token));
    settings::set_value("gbteam", t.team);
    ESP_LOGI(TAG, "Grok Bot account linked");
}

Poll login_wait(const Login& l, const std::function<bool()>& keep_going, Token* out) {
    int errors = 0;
    for (int attempt = 0; attempt < 150; attempt++) {
        Poll p = login_poll(l, out);
        if (p == Poll::Ok || p == Poll::Denied) return p;
        if (p == Poll::Pending) errors = 0;
        else if (++errors >= 3) return Poll::Failed;
        double wait = 1000;
        for (int i = 0; i < attempt && wait < 10000; i++) wait *= 1.2;
        int ms = wait > 10000 ? 10000 : (int)wait;
        for (int t = 0; t < ms; t += 200) {
            if (keep_going && !keep_going()) return Poll::Failed;
            sleep_ms(200);
        }
    }
    return Poll::Failed;
}

void logout() {
    settings::set_value("gbtok", "");
    settings::set_value("gbteam", "");
    {
        std::lock_guard<std::mutex> lk(s_side_mu);
        s_side.clear();
        s_side_loaded = true;
    }
    settings::erase_blob("gbside");
}

Err poll_messages(const std::string& agent_id, const std::string& session_id, Cursor* cur,
                  std::vector<BotMessage>* out) {
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    // A look at the newest row first: the chat's last 20 rows are 200 to 340 KB, and this is asked every 4 s while a
    // bot owes an answer. Nothing new since the cursor (as a rule), or no cursor yet (only the newest row's place is
    // wanted): that one row was all it took. Something new: the 20, as before. At -88 dBm the 20 every 4 s, over a
    // call, left the call's own stream with nothing for half a minute (2026-12-02).
    cJSON* res = nullptr;
    for (int limit : {1, 20}) {
        cJSON* b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "agentId", agent_id.c_str());
        cJSON_AddStringToObject(b, "sessionId", session_id.c_str());
        cJSON_AddNumberToObject(b, "limit", limit);
        Err e = rpc(c, "GrokBotService", "ListGrokBotTranscriptEntries", b, &res);
        if (e != Err::Ok) return e;
        if (limit != 1) break;
        const uint32_t g = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(res, "generation"));
        uint64_t newest = 0;
        const cJSON* r;
        cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(res, "entries")) newest = std::max(newest, entry_seq(r));
        if (!cur->seq || g != cur->generation || newest <= cur->seq) break;  // this row says it all
        cJSON_Delete(res);
        res = nullptr;
    }
    const uint32_t gen = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(res, "generation"));
    const bool fresh = !cur->seq || gen != cur->generation;
    std::vector<std::pair<uint64_t, const cJSON*>> rows;
    uint64_t top = cur->seq;
    const cJSON* row;
    cJSON_ArrayForEach(row, cJSON_GetObjectItemCaseSensitive(res, "entries")) {
        const uint64_t s = entry_seq(row);
        if (fresh) top = std::max(top, s);
        else if (s > cur->seq) rows.push_back({s, row});
    }
    std::sort(rows.begin(), rows.end(),
              [](const std::pair<uint64_t, const cJSON*>& x, const std::pair<uint64_t, const cJSON*>& y) {
                  return x.first < y.first;
              });
    for (const auto& r : rows) {
        top = r.first;
        std::string raw;
        if (!util::base64_decode(jstr(r.second, "body"), &raw)) continue;
        cJSON* body = cJSON_ParseWithLength(raw.data(), raw.size());
        const cJSON* msg = cJSON_GetObjectItemCaseSensitive(body, "message");
        if (jstr(body, "kind") == "send-message" && cJSON_IsObject(msg) && jstr(msg, "type") == "text") {
            std::string id = jstr(r.second, "entryId");
            if (id.empty()) id = jstr(body, "id");
            out->push_back({id, jstr(msg, "content"), jstr(msg, "channel")});
        }
        cJSON_Delete(body);
    }
    if (fresh) cur->generation = gen;
    cur->seq = top ? top : cur->seq;
    cJSON_Delete(res);
    return Err::Ok;
}

Err list_agents(std::vector<Agent>* out) {
    out->clear();
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    cJSON* b = cJSON_CreateObject();
    cJSON_AddBoolToObject(b, "includeTeamAgents", true);
    cJSON* res;
    Err e = rpc(c, "GrokBotService", "ListGrokBotAgents", b, &res);
    if (e != Err::Ok) return e;
    const cJSON* a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(res, "agents")) {
        Agent g;
        g.id = jstr(a, "agentId");
        if (g.id.empty()) continue;
        g.name = jstr(a, "name");
        g.title = jstr(a, "title");
        g.description = jstr(a, "description");
        g.shape = jstr(a, "avatarShape");
        g.color = jstr(a, "avatarColor");
        g.avatar_url = jstr(a, "avatarUrl");
        g.avatar_version = jstr(a, "avatarVersion");
        g.session_id = jstr(a, "viewerSessionId");
        g.voice_id = jstr(a, "voiceId");
        g.voice_lang = jstr(a, "voiceLanguage");
        const cJSON* vs = cJSON_GetObjectItemCaseSensitive(a, "voiceSpeed");
        if (cJSON_IsNumber(vs)) g.voice_speed = (float)vs->valuedouble;
        g.room = is_room(cJSON_GetObjectItemCaseSensitive(a, "kind"));
        const cJSON* m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(a, "memberAgentIds")) {
            if (cJSON_IsString(m) && m->valuestring) g.members.push_back(m->valuestring);
        }
        out->push_back(std::move(g));
    }
    cJSON_Delete(res);
    ESP_LOGI(TAG, "%u bots", (unsigned)out->size());
    return Err::Ok;
}

Err mint_voice_secret(VoiceSecret* out) {
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    cJSON* res;
    Err e = rpc(c, "GrokBotService", "MintSandVoiceCallSecret", cJSON_CreateObject(), &res, 15000);
    if (e != Err::Ok) return e;
    out->client_secret = jstr(res, "clientSecret");
    out->model = jstr(res, "model");
    out->websocket_url = jstr(res, "websocketUrl");
    out->expires_at = (int64_t)ju64(res, "expiresAtUnixSeconds");
    cJSON_Delete(res);
    return out->client_secret.empty() || out->websocket_url.empty() ? Err::Protocol : Err::Ok;
}

Err voice_harness(const char* method, const std::string& json, void** out) {
    *out = nullptr;
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    cJSON* body = cJSON_Parse(json.c_str());
    if (!body) return Err::Protocol;
    cJSON* res;
    // Like the app: the voice-call session and tool calls carry the time zone too.
    Err e = rpc(c, "GrokBotService", method, body, &res, 20000, account_tz().c_str());
    if (e == Err::Ok) *out = res;
    return e;
}

Err refresh_time_zone() {
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    cJSON* res;
    Err e = rpc(c, "GrokBotService", "GetGrokBotUserMcpSettings", cJSON_CreateObject(), &res, 15000);
    if (e != Err::Ok) return e;
    const cJSON* st = cJSON_GetObjectItemCaseSensitive(res, "settings");
    std::string z = jstr(st, "userTimeZoneOverride");
    z.erase(0, z.find_first_not_of(" \t"));
    z.erase(z.find_last_not_of(" \t") + 1);
    if (z.empty()) z = jstr(st, "userTimeZone");
    cJSON_Delete(res);
    if (z.empty() || z == account_tz()) return Err::Ok;
    {
        std::lock_guard<std::mutex> lk(s_tz_mu);
        s_tz = z;
    }
    settings::save_blob("acct_tz", z);
    ESP_LOGI(TAG, "time zone from the account: %s", z.c_str());
    return Err::Ok;
}

std::string time_zone() { return account_tz(); }

Err refresh_sidebar() {
    Creds c = creds();
    if (c.token.empty()) return Err::Unauthorized;
    cJSON* res;
    Err e = rpc(c, "GrokBotService", "GetGrokBotUserRuntimeSettings", cJSON_CreateObject(), &res, 15000);
    if (e != Err::Ok) return e;
    const cJSON* st = cJSON_GetObjectItemCaseSensitive(res, "settings");
    cJSON* out = cJSON_CreateObject();
    const std::string main = jstr(st, "mainAgentId");
    cJSON_AddStringToObject(out, "main", main.empty() ? "" : ("gb:" + main).c_str());
    cJSON* secs = cJSON_AddArrayToObject(out, "sections");
    const cJSON* sec;
    cJSON_ArrayForEach(sec, cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(st, "sidebarSections"), "sections")) {
        const std::string name = jstr(sec, "name");
        if (name.empty()) continue;
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", name.c_str());
        cJSON* ids = cJSON_AddArrayToObject(o, "ids");
        const cJSON* id;
        cJSON_ArrayForEach(id, cJSON_GetObjectItemCaseSensitive(sec, "agentIds")) {
            if (cJSON_IsString(id) && id->valuestring && *id->valuestring)
                cJSON_AddItemToArray(ids, cJSON_CreateString(("gb:" + std::string(id->valuestring)).c_str()));
        }
        cJSON_AddItemToArray(secs, o);
    }
    cJSON* pins = cJSON_AddArrayToObject(out, "pinned");
    const cJSON* pin;
    cJSON_ArrayForEach(pin, cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(st, "pinnedAgents"), "agentIds")) {
        if (cJSON_IsString(pin) && pin->valuestring && *pin->valuestring)
            cJSON_AddItemToArray(pins, cJSON_CreateString(("gb:" + std::string(pin->valuestring)).c_str()));
    }
    cJSON_Delete(res);
    // Bots hidden in the app ("Hidden Bots" at the bottom of its sidebar) stay listed in their section; the hiding
    // is each bot's own client state (hiddenFromSidebar).
    cJSON* hid = cJSON_AddArrayToObject(out, "hidden");
    if (rpc(c, "GrokBotService", "ListGrokBotAgentStatuses", cJSON_CreateObject(), &res, 15000) == Err::Ok) {
        const cJSON* s;
        cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(res, "statuses")) {
            const cJSON* cl = cJSON_GetObjectItemCaseSensitive(s, "client");
            const std::string id = jstr(s, "agentId");
            if (!id.empty() && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cl, "hiddenFromSidebar")))
                cJSON_AddItemToArray(hid, cJSON_CreateString(("gb:" + id).c_str()));
        }
        cJSON_Delete(res);
    } else {
        // The app no longer calls ListGrokBotAgentStatuses (gone by 1.13.1); once the service stops answering it, each
        // bot in the agent list says whether it's hidden (GrokBotAgent.hidden_from_sidebar).
        cJSON* b = cJSON_CreateObject();
        cJSON_AddBoolToObject(b, "includeTeamAgents", true);
        if (rpc(c, "GrokBotService", "ListGrokBotAgents", b, &res, 15000) == Err::Ok) {
            const cJSON* a;
            cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(res, "agents")) {
                const std::string id = jstr(a, "agentId");
                if (!id.empty() && jbool(a, "hiddenFromSidebar")) cJSON_AddItemToArray(hid, cJSON_CreateString(("gb:" + id).c_str()));
            }
            cJSON_Delete(res);
        }
    }
    char* txt = cJSON_PrintUnformatted(out);
    const std::string js = txt ? txt : "null";
    cJSON_free(txt);
    cJSON_Delete(out);
    {
        std::lock_guard<std::mutex> lk(s_side_mu);
        s_side_loaded = true;
        if (js == s_side) return Err::Ok;
        s_side = js;
    }
    settings::save_blob("gbside", js);
    ESP_LOGI(TAG, "sidebar from the account: %u bytes", (unsigned)js.size());
    return Err::Ok;
}

std::string sidebar_main() {
    cJSON* o = cJSON_Parse(sidebar_json().c_str());
    std::string m = o ? jstr(o, "main") : "";
    cJSON_Delete(o);
    return m;
}

std::vector<std::string> sidebar_pinned() {
    cJSON* o = cJSON_Parse(sidebar_json().c_str());
    std::vector<std::string> out;
    const cJSON* id;
    cJSON_ArrayForEach(id, cJSON_GetObjectItemCaseSensitive(o, "pinned")) {
        if (cJSON_IsString(id) && id->valuestring && *id->valuestring) out.push_back(id->valuestring);
    }
    cJSON_Delete(o);
    return out;
}

std::string sidebar_json() {
    std::lock_guard<std::mutex> lk(s_side_mu);
    if (!s_side_loaded) {
        s_side = settings::load_blob("gbside");
        s_side_loaded = true;
    }
    return s_side.empty() ? "null" : s_side;
}

int raw_rpc(const std::string& service, const std::string& method, const std::string& json, std::string* out) {
    Creds c = creds();
    httpc::Request r;
    r.method = "POST";
    r.url = std::string(API) + "/aiserver.v1." + service + "/" + method;
    client_headers(r, c.token, c.team);
    r.headers.push_back({"content-type", "application/json"});
    r.body = json;
    return httpc::fetch(r, out, nullptr, 4 * 1024 * 1024);
}

Err run_turn(const std::string& agent_id, const std::string& session_id, const TurnCallbacks& cb,
             std::string* detail, Cursor* end) {
    Turn t;
    t.c = creds();
    if (t.c.token.empty()) return Err::Unauthorized;
    t.agent = agent_id;
    t.session = session_id;
    t.message_id = util::uuid4();
    t.cb = &cb;
    t.t0 = t.last_activity = mono_ms();

    int reconnects = 0;
    while (t.finished == Turn::Running) {
        if (!t.have_cursor) {
            Err e = t.tail();
            if (e == Err::Unauthorized) {
                t.fail(e);
                break;
            }
            if (e != Err::Ok) {
                // Cannot follow the transcript; only acceptable if we have nothing in flight yet.
                if (!t.sent || ++reconnects > MAX_RECONNECTS) {
                    t.fail(e, "transcript");
                    break;
                }
                sleep_ms(1000);
                continue;
            }
        }
        int http = 0;
        Err e = t.watch_once(&http);
        if (t.finished != Turn::Running) break;
        if (e == Err::Unauthorized) {
            t.fail(e);
            break;
        }
        // The watch failed or closed. Make sure the prompt still goes out, then resume from the cursor.
        while (!t.sent && t.finished == Turn::Running) {
            if (cb.cancelled && cb.cancelled()) t.fail(Err::Cancelled);
            else t.try_send();
            if (!t.sent) sleep_ms(100);
        }
        if (t.finished != Turn::Running) break;
        if (++reconnects > MAX_RECONNECTS) {
            t.fail(Err::Network, "watch " + std::to_string(http));
            break;
        }
        ESP_LOGW(TAG, "watch closed (%d), reconnect %d", http, reconnects);
        for (int i = 0; i < 5 && t.finished == Turn::Running; i++) {
            sleep_ms(200);
            if (!t.tick()) break;
        }
    }
    t.set_activity("");
    if (t.finished == Turn::Done) t.catch_up();
    if (detail) *detail = t.detail;
    if (end && t.have_cursor) {
        end->seq = t.after_seq;
        end->generation = t.generation;
    }
    if (t.finished == Turn::Done) return Err::Ok;
    ESP_LOGW(TAG, "turn ended: %s %s", err_str(t.err), t.detail.c_str());
    return t.err;
}

}  // namespace grokbot
