#include <algorithm>
#include <cstring>
#include <atomic>
#include <mutex>
#include <vector>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ext.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "net.h"
#include "sdkconfig.h"
#include "util.h"
#include "ws.h"
#ifdef THEPUK_PROFILE
#include "profile.h"
#endif

static const char* TAG = "ws";

namespace ws {

struct Client {
    esp_websocket_client_handle_t h = nullptr;
    OnText on_text;
    OnClose on_close;
    OnBinary on_binary;
    EventGroupHandle_t eg = nullptr;
    std::mutex mu;  // guards closing/closed_sent against the client task
    std::mutex send_mu;
    bool closing = false, closed_sent = false;
    std::string msg;  // message being reassembled
    bool in_msg = false;
    bool msg_binary = false;  // msg is a binary message (on_binary)
    int close_code = 0;
    std::string close_why;  // the close frame's own words, when it has any
    int http_status = 0;    // a refused upgrade's HTTP status (xAI: 404 for an agent it doesn't have, 401 for a bad key)
    std::string headers;  // must outlive the config
    struct Tls* tls = nullptr;             // the TLS transport under this socket, kept from one socket to the next
    esp_transport_handle_t wss = nullptr;  // and the websocket transport over it, this socket's own
    bool tls_drop = false;                 // don't keep `tls` after this socket (it failed, or left no session)
    uint32_t id = 0;                       // ws::id()
    std::atomic<uint32_t> pong{0};         // ws::pong()
    bool sending = false;                  // a send is under way (s_live_mu): only then is the socket's fd its own
};

// A full TLS handshake can stall the screen while the socket task runs at the network task's priority.
// A server that gave a session ticket takes the session back on the next connection: no certificates,
// no key exchange, one round trip less. The ticket lives in the TLS transport, so the transport is built here, one
// a host, and handed to the websocket client (which makes a new one with every socket otherwise). A server that
// doesn't know the ticket any more does the full handshake, as before.
struct Tls {
    std::string key;  // host:port
    esp_transport_handle_t ssl = nullptr;
    bool busy = false;     // under a socket now (a transport is one connection)
    bool session = false;  // holds a session to offer
    uint32_t used = 0;     // s_tls_clock at its last socket: the one unused longest goes first
};

namespace {

constexpr EventBits_t CONNECTED = 1, FAILED = 2;

// The sockets that are open, for abort_send(): it comes from another task than the one that owns the socket, so it
// names the socket by a number (a pointer could be a closed socket's, or a new one's at the same place).
std::mutex s_live_mu;
std::vector<Client*> s_live;
uint32_t s_next_id = 0;
std::atomic<bool> s_test_plain{false};  // test_plain()

// A send under way, for abort_send().
struct Sending {
    Client* c;
    explicit Sending(Client* c) : c(c) {
        std::lock_guard<std::mutex> lk(s_live_mu);
        c->sending = true;
    }
    ~Sending() {
        std::lock_guard<std::mutex> lk(s_live_mu);
        c->sending = false;
    }
};

#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
constexpr size_t TLS_KEPT = 4;  // hosts: a few KB each, in PSRAM (the session holds the server's certificate)
std::mutex s_tls_mu;
std::vector<Tls*> s_tls;  // the ones kept, busy or not
uint32_t s_tls_clock = 0;

void tls_destroy(Tls* t) {
    esp_transport_destroy(t->ssl);  // with its session
    delete t;
}

// The kept transport for this host if it is free, a new one otherwise (kept later, if it gets a session).
Tls* tls_take(const std::string& key) {
    std::lock_guard<std::mutex> lk(s_tls_mu);
    for (Tls* t : s_tls)
        if (t->key == key && !t->busy) {
            t->busy = true;
            t->used = ++s_tls_clock;
            return t;
        }
    Tls* t = new Tls;
    t->key = key;
    t->ssl = esp_transport_ssl_init();
    if (!t->ssl) {
        delete t;
        return nullptr;
    }
    esp_transport_set_default_port(t->ssl, 443);
    esp_transport_ssl_crt_bundle_attach(t->ssl, esp_crt_bundle_attach);
    t->busy = true;
    t->used = ++s_tls_clock;
    return t;
}

// Its socket is gone (and closed it). Kept when it holds a session, one a host, TLS_KEPT in all.
void tls_release(Tls* t, bool keep) {
    std::lock_guard<std::mutex> lk(s_tls_mu);
    const auto at = std::find(s_tls.begin(), s_tls.end(), t);
    if (!keep || !t->session) {
        if (at != s_tls.end()) s_tls.erase(at);
        tls_destroy(t);
        return;
    }
    t->busy = false;
    if (at != s_tls.end()) return;
    for (auto it = s_tls.begin(); it != s_tls.end();) {  // an older one of this host: this session is the newer
        if ((*it)->key == t->key && !(*it)->busy) {
            tls_destroy(*it);
            it = s_tls.erase(it);
        } else {
            ++it;
        }
    }
    s_tls.push_back(t);
    while (s_tls.size() > TLS_KEPT) {
        auto old = s_tls.end();
        for (auto it = s_tls.begin(); it != s_tls.end(); ++it)
            if (!(*it)->busy && *it != t && (old == s_tls.end() || (*it)->used < (*old)->used)) old = it;
        if (old == s_tls.end()) break;
        tls_destroy(*old);
        s_tls.erase(old);
    }
}

// wss://host[:port][/path?query] in parts. False for anything else (ws://: no TLS, the client's own transport).
bool split_wss(const std::string& url, std::string* key, std::string* path) {
    if (url.compare(0, 6, "wss://") != 0) return false;
    const size_t slash = url.find_first_of("/?", 6);
    std::string host = url.substr(6, slash == std::string::npos ? std::string::npos : slash - 6);
    if (host.empty() || host.find('@') != std::string::npos) return false;
    if (host.find(':') == std::string::npos) host += ":443";
    *key = host;
    *path = slash == std::string::npos ? "/" : url.substr(slash);
    if ((*path)[0] == '?') *path = "/" + *path;
    return true;
}
#endif

void notify_closed(Client* c, const char* why) {
    {
        std::lock_guard<std::mutex> lk(c->mu);
        if (c->closing || c->closed_sent) return;
        c->closed_sent = true;
    }
    if (c->on_close) c->on_close(c->close_code, c->close_why.empty() ? why : c->close_why.c_str());
}

void on_event(void* arg, esp_event_base_t, int32_t id, void* data) {
    Client* c = static_cast<Client*>(arg);
    auto* d = static_cast<esp_websocket_event_data_t*>(data);
    switch (id) {
#ifdef THEPUK_PROFILE
        case WEBSOCKET_EVENT_BEFORE_CONNECT:
            profile::watch(xTaskGetCurrentTaskHandle());
            break;
#endif
        case WEBSOCKET_EVENT_CONNECTED:
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
            if (c->tls) {  // this connection's session, for the next socket to this host
                const bool offered = c->tls->session;
                esp_transport_ssl_session_ticket_operation(c->tls->ssl, ESP_TRANSPORT_SESSION_TICKET_SAVE);
                c->tls->session =
                    esp_transport_ssl_session_ticket_operation(c->tls->ssl, ESP_TRANSPORT_SESSION_TICKET_USE) == ESP_OK;
                if (!c->tls->session) c->tls_drop = true;  // none saved: the transport still points at the old one
                ESP_LOGI(TAG, "connected to %s%s", c->tls->key.c_str(), offered ? ", a kept TLS session offered" : "");
            }
#endif
            if (uxTaskPriorityGet(nullptr) < 4) vTaskPrioritySet(nullptr, 4);
#if defined(THEPUK_PROFILE) && configGENERATE_RUN_TIME_STATS
            {  // the processor time the connection took (this task is new with each socket): mostly the TLS handshake
                TaskStatus_t st;
                vTaskGetInfo(nullptr, &st, pdFALSE, eRunning);
                int on1 = 0;
                const int lifted = profile::watch(nullptr, &on1);
                ESP_LOGI(TAG, "prof: connected, the socket's task ran %u ms for it: %d ms of the time above its priority, %d ms seen on core 1",
                         (unsigned)(st.ulRunTimeCounter / 1000), lifted, on1);
            }
#endif
            xEventGroupSetBits(c->eg, CONNECTED);
            break;
        case WEBSOCKET_EVENT_DATA: {
            const int op = d->op_code;
            if (op == 0x8) {  // close frame: status code in the first two bytes
                if (d->data_len >= 2)
                    c->close_code = ((uint8_t)d->data_ptr[0] << 8) | (uint8_t)d->data_ptr[1];
                // ...and the reason after them, in words: "The AI agent you are trying to reach is not available"
                // was all ElevenLabs said when it refused every call of an account (2026-12-02), and the puck showed
                // "Couldn't start the call" with nothing in its log.
                if (d->data_len > 2 && d->payload_offset == 0)
                    c->close_why.assign(d->data_ptr + 2, std::min(d->data_len - 2, 200));
                break;
            }
            if (op == 0xA && d->data_len == 4 && d->payload_offset == 0) {  // pong: to a ping() if it has its number
                uint32_t number;
                memcpy(&number, d->data_ptr, 4);
                c->pong = number;
                break;
            }
            if (op == 0x2 && !c->on_binary) break;  // binary nobody asked for
            if (op != 0x1 && op != 0x2 && op != 0x0) break;  // ping, pong
            if (op != 0x0 && d->payload_offset == 0) {
                c->msg.clear();
                c->in_msg = true;
                c->msg_binary = op == 0x2;
            }
            if (!c->in_msg) break;
            if (d->payload_offset == 0) {
                // Its memory first: an allocation that fails restarts the puck, and a message that is missed doesn't
                // (a piece of a reply's audio, most often: nothing else is that big).
                const size_t need = c->msg.size() + d->payload_len;
                if (util::room() < need) {
                    ESP_LOGW(TAG, "no memory for a message of %u KB: dropped", (unsigned)(need / 1024));
                    std::string().swap(c->msg);
                    c->in_msg = false;
                    break;
                }
                c->msg.reserve(need);  // one allocation, not doubling
            }
            if (d->data_len > 0) c->msg.append(d->data_ptr, d->data_len);
            const bool frame_done = d->payload_offset + d->data_len >= d->payload_len;
            if (frame_done && d->fin) {
                c->in_msg = false;
                bool closing;
                {
                    std::lock_guard<std::mutex> lk(c->mu);
                    closing = c->closing;
                }
                if (closing) {
                } else if (c->msg_binary) {
                    c->on_binary(reinterpret_cast<const uint8_t*>(c->msg.data()), c->msg.size());
                } else if (c->on_text) {
                    c->on_text(std::move(c->msg));
                }
                c->msg.clear();
            }
            break;
        }
        case WEBSOCKET_EVENT_ERROR:
#ifdef THEPUK_PROFILE
            profile::watch(nullptr);
#endif
            if (d->error_handle.esp_ws_handshake_status_code > 0) c->http_status = d->error_handle.esp_ws_handshake_status_code;
            xEventGroupSetBits(c->eg, FAILED);
            break;
        case WEBSOCKET_EVENT_DISCONNECTED:
#ifdef THEPUK_PROFILE
            profile::watch(nullptr);
#endif
            xEventGroupSetBits(c->eg, FAILED);
            notify_closed(c, "disconnected");
            break;
        case WEBSOCKET_EVENT_CLOSED:
            xEventGroupSetBits(c->eg, FAILED);
            notify_closed(c, "closed");
            break;
        default:
            break;
    }
}

}  // namespace

// A socket's task takes its 8 KB stack from PSRAM: in internal RAM it needs them in one piece, which a second socket
// didn't find beside the first ("Error create websocket task"). The task runs the TLS handshake and every callback
// (ws.h), so none of them may write flash.
// The WebSocket client makes its task with xTaskCreatePinnedToCore, whose stack is internal RAM, and ends it with
// vTaskDelete; release 1.8.0 has no option for another place. So its source is compiled with these two in place of
// those calls (thepuk_ws_task_hooks, thepuk_sources.cmake). What removes them: the client's own
// CONFIG_ESP_WS_CLIENT_TASK_STACK_IN_EXT_RAM, in its repository and no release yet.
extern "C" BaseType_t thepuk_ws_task_create(TaskFunction_t fn, const char* name, configSTACK_DEPTH_TYPE stack, void* arg,
                                            UBaseType_t priority, TaskHandle_t* task, BaseType_t core) {
    // Internal RAM if PSRAM has none.
    if (ext::socket_tuning().psram_stack && xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, priority, task, core,
                                                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
        return pdPASS;
    return xTaskCreatePinnedToCore(fn, name, stack, arg, priority, task, core);
}

// The client's task ends itself (task is null). A stack that was allocated apart from the task is freed apart.
extern "C" void thepuk_ws_task_delete(TaskHandle_t task) {
    StackType_t* stack;
    StaticTask_t* tcb;
    if (xTaskGetStaticBuffers(task, &stack, &tcb) == pdTRUE) vTaskDeleteWithCaps(task);
    else vTaskDelete(task);
}

// The client's reads go through this (thepuk_ws_task_hooks, as the two above). A send that fails drops the connection
// from the sender's task; the socket's task, which was waiting for the client's lock to read, then reads without
// looking again, and that read waits in select() on no socket at all for the whole read timeout: 30 s in which close()
// waits for the task. xai on a weak link, 2026-12-03: after a send that timed out, "Call dropped" came 30 s late, or
// the next question waited that long. A socket that is closed fails the read at once.
// What removes it: a client that looks at its state again once it has the lock (release 1.8.0 doesn't).
extern "C" int thepuk_ws_transport_read(esp_transport_handle_t t, char* buf, int len, int timeout_ms) {
    if (esp_transport_get_socket(t) < 0 && !ws::test_plain()) return -1;
    return esp_transport_read(t, buf, len, timeout_ms);
}

// The transports made here for a socket, once its client is gone: the websocket one, and the TLS one kept or not.
static void free_transports(Client* c, bool keep) {
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    if (c->wss) esp_transport_destroy(c->wss);
    c->wss = nullptr;
    if (c->tls) tls_release(c->tls, keep);
    c->tls = nullptr;
#endif
}


Client* open(const Options& opt, OnText on_text, OnClose on_close, std::string* err) {
    // Before net::start() a socket would be an assert in lwIP: a failed open instead, which its caller retries.
    if (!net::started()) {
        ESP_LOGW(TAG, "the network isn't started yet");
        if (err) *err = "the network isn't started yet";
        return nullptr;
    }
    Client* c = new Client;
    c->on_text = std::move(on_text);
    c->on_close = std::move(on_close);
    c->on_binary = opt.on_binary;
    c->eg = xEventGroupCreate();
    for (const auto& h : opt.headers) c->headers += h.first + ": " + h.second + "\r\n";

    esp_websocket_client_config_t cfg = {};
    cfg.uri = opt.url.c_str();
    cfg.subprotocol = opt.subprotocol.empty() ? nullptr : opt.subprotocol.c_str();
    cfg.headers = c->headers.empty() ? nullptr : c->headers.c_str();
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_reconnect = true;
    cfg.buffer_size = 8192;
    cfg.task_stack = 8 * 1024;
    cfg.task_prio = 4;  // below the call task (5): above it, the socket task took its lock back between frames while a
                        // reply streamed in, and the call's sends (a cancel) timed out after 5 s
    // Without core affinity, while the socket connects its task can be lifted to the network task's priority (18) in most calls (lwIP's short locks pass priority on, and the
    // client holds its own lock through the connect, so FreeRTOS keeps it there), and runs the TLS handshake's 0.7 s
    // of arithmetic at that. Where it starts (core 1) that stops the screen for the while; on core 0 it would stop
    // the microphone's and the speaker's tasks.
    const auto tuning = ext::socket_tuning();
    if (tuning.core >= 0) {
        cfg.task_core_id_set = true;
        cfg.task_core_id = tuning.core;
    }
    cfg.task_prio = tuning.connect_priority;
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    std::string key, path;
    const bool kept = tuning.resume_tls && split_wss(opt.url, &key, &path);
    if (kept && (c->tls = tls_take(key))) {
        if (c->tls->session) esp_transport_ssl_session_ticket_operation(c->tls->ssl, ESP_TRANSPORT_SESSION_TICKET_USE);
        c->wss = esp_transport_ws_init(c->tls->ssl);
        if (c->wss) {
            // What the client sets on a transport of its own (it leaves one it is handed as it is).
            esp_transport_ws_config_t wcfg = {};
            wcfg.ws_path = path.c_str();
            wcfg.sub_protocol = cfg.subprotocol;
            wcfg.headers = cfg.headers;
            wcfg.propagate_control_frames = true;
            esp_transport_set_default_port(c->wss, 443);
            if (esp_transport_ws_set_config(c->wss, &wcfg) == ESP_OK) cfg.ext_transport = c->wss;
        }
        if (!cfg.ext_transport) {  // out of memory: the client's own transports
            if (c->wss) esp_transport_destroy(c->wss);
            c->wss = nullptr;
            tls_release(c->tls, false);
            c->tls = nullptr;
        }
    }
#endif
    cfg.network_timeout_ms = std::max(opt.timeout_ms, opt.io_timeout_ms);  // also the socket's receive/send timeout
                                                                         // (open() still gives up after timeout_ms)
    cfg.ping_interval_sec = 15;
    cfg.pingpong_timeout_sec = 120;
    // No disconnect on a late pong: on a weak link it waits behind a long reply's audio, which itself can take
    // minutes to arrive. At 30 s, then at 120 s, pucks at -86 dBm dropped calls mid-answer while data still flowed.
    // A dead link is caught elsewhere: reads and sends time out (io_timeout_ms), a turn with no reply gives up, and
    // an idle call hangs up after 2 minutes.
    cfg.disable_pingpong_discon = true;

    c->h = esp_websocket_client_init(&cfg);
    if (!c->h) {
        *err = "init failed";
        free_transports(c, false);
        vEventGroupDelete(c->eg);
        delete c;
        return nullptr;
    }
    esp_websocket_register_events(c->h, WEBSOCKET_EVENT_ANY, on_event, c);
    if (esp_websocket_client_start(c->h) != ESP_OK) {
        *err = "start failed";
        esp_websocket_client_destroy(c->h);
        free_transports(c, false);
        vEventGroupDelete(c->eg);
        delete c;
        return nullptr;
    }
    EventBits_t bits = xEventGroupWaitBits(c->eg, CONNECTED | FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(opt.timeout_ms));
    if (!(bits & CONNECTED)) {
        // "HTTP 404" as the simulator's socket says it: realtime reads the status from it (an agent xAI doesn't have
        // said only "Couldn't start the call" on the puck).
        *err = !(bits & FAILED) ? "timeout" : c->http_status ? "handshake failed: HTTP " + std::to_string(c->http_status) : "handshake failed";
        c->tls_drop = true;  // whatever it was, the next try starts from nothing
        // Strip the query because it can carry a short-lived signature.
    ESP_LOGW(TAG, "open %s: %s", opt.url.substr(0, opt.url.find('?')).c_str(), err->c_str());
        close(c);
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lk(s_live_mu);
        c->id = ++s_next_id;
        s_live.push_back(c);
    }
    return c;
}

bool ping(Client* c, uint32_t number) {
    if (!c || !number || !esp_websocket_client_is_connected(c->h)) return false;
    std::lock_guard<std::mutex> lk(c->send_mu);
    Sending s(c);
    return esp_websocket_client_send_with_opcode(c->h, WS_TRANSPORT_OPCODES_PING, reinterpret_cast<const uint8_t*>(&number), 4,
                                                 pdMS_TO_TICKS(15000)) == 4;
}

uint32_t pong(Client* c) { return c ? c->pong.load() : 0; }

uint32_t id(Client* c) { return c ? c->id : 0; }

void test_plain(bool on) { s_test_plain = on; }
bool test_plain() { return s_test_plain; }

// How: the socket is shut down under the send. A send waits in select() for room in the socket, or in a blocking
// write; lwIP wakes both when the socket is shut down from another task (LWIP_NETCONN_FULLDUPLEX), the write fails,
// and the client drops the connection as it does after a send that timed out.
// Only while a send is under way: it holds the client's lock, so nobody else closes the socket and its fd is this
// socket's (a closed socket's number goes to the next socket that opens).
void abort_send(uint32_t id) {
    if (!id || s_test_plain) return;
    std::lock_guard<std::mutex> lk(s_live_mu);
    for (Client* c : s_live) {
        if (c->id != id) continue;
        const int fd = c->sending && c->wss ? esp_transport_get_socket(c->wss) : -1;
        if (fd >= 0) {
            ESP_LOGI(TAG, "a send was waiting on the link: given up");
            shutdown(fd, SHUT_RDWR);
        }
        return;
    }
}

bool send_text(Client* c, const std::string& msg) {
    if (!c || !esp_websocket_client_is_connected(c->h)) return false;
    std::lock_guard<std::mutex> lk(c->send_mu);
    Sending s(c);
    // A write that can't go out within this time drops the connection (the client aborts on it): at 5 s an uplink
    // that stalled a few seconds ended calls at -79 and -88 dBm while the server was hearing the question fine.
    return esp_websocket_client_send_text(c->h, msg.data(), (int)msg.size(), pdMS_TO_TICKS(15000)) == (int)msg.size();
}

bool send_binary(Client* c, const void* data, size_t len) {
    if (!c || !esp_websocket_client_is_connected(c->h)) return false;
    std::lock_guard<std::mutex> lk(c->send_mu);
    Sending s(c);
    return esp_websocket_client_send_bin(c->h, static_cast<const char*>(data), (int)len, pdMS_TO_TICKS(15000)) ==
           (int)len;
}

void close(Client* c, bool graceful) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lk(s_live_mu);
        s_live.erase(std::remove(s_live.begin(), s_live.end(), c), s_live.end());
    }
    {
        std::lock_guard<std::mutex> lk(c->mu);
        c->closing = true;
    }
    if (graceful && esp_websocket_client_is_connected(c->h)) esp_websocket_client_close(c->h, pdMS_TO_TICKS(1000));
    esp_websocket_client_destroy(c->h);  // stops its task, which closes the transports
    free_transports(c, !c->tls_drop);
    vEventGroupDelete(c->eg);
    delete c;
}

}  // namespace ws
