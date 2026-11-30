#include <algorithm>
#include <mutex>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "ws.h"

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
    std::string headers;  // must outlive the config
};

namespace {

constexpr EventBits_t CONNECTED = 1, FAILED = 2;

void notify_closed(Client* c, const char* why) {
    {
        std::lock_guard<std::mutex> lk(c->mu);
        if (c->closing || c->closed_sent) return;
        c->closed_sent = true;
    }
    if (c->on_close) c->on_close(c->close_code, why);
}

void on_event(void* arg, esp_event_base_t, int32_t id, void* data) {
    Client* c = static_cast<Client*>(arg);
    auto* d = static_cast<esp_websocket_event_data_t*>(data);
    switch (id) {
        case WEBSOCKET_EVENT_CONNECTED:
            xEventGroupSetBits(c->eg, CONNECTED);
            break;
        case WEBSOCKET_EVENT_DATA: {
            const int op = d->op_code;
            if (op == 0x8) {  // close frame: status code in the first two bytes
                if (d->data_len >= 2)
                    c->close_code = ((uint8_t)d->data_ptr[0] << 8) | (uint8_t)d->data_ptr[1];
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
            if (d->payload_offset == 0) c->msg.reserve(c->msg.size() + d->payload_len);  // one allocation, not doubling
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
            xEventGroupSetBits(c->eg, FAILED);
            break;
        case WEBSOCKET_EVENT_DISCONNECTED:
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

Client* open(const Options& opt, OnText on_text, OnClose on_close, std::string* err) {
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
        vEventGroupDelete(c->eg);
        delete c;
        return nullptr;
    }
    esp_websocket_register_events(c->h, WEBSOCKET_EVENT_ANY, on_event, c);
    if (esp_websocket_client_start(c->h) != ESP_OK) {
        *err = "start failed";
        esp_websocket_client_destroy(c->h);
        vEventGroupDelete(c->eg);
        delete c;
        return nullptr;
    }
    EventBits_t bits = xEventGroupWaitBits(c->eg, CONNECTED | FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(opt.timeout_ms));
    if (!(bits & CONNECTED)) {
        *err = bits & FAILED ? "handshake failed" : "timeout";
        // Strip query string in logs so signed URLs or tokens are never printed.
    ESP_LOGW(TAG, "open %s: %s", opt.url.substr(0, opt.url.find('?')).c_str(), err->c_str());
        close(c);
        return nullptr;
    }
    return c;
}

bool send_text(Client* c, const std::string& msg) {
    if (!c || !esp_websocket_client_is_connected(c->h)) return false;
    std::lock_guard<std::mutex> lk(c->send_mu);
    // A write that can't go out within this time drops the connection (the client aborts on it): at 5 s an uplink
    // that stalled a few seconds ended calls at -79 and -88 dBm while the server was hearing the question fine.
    return esp_websocket_client_send_text(c->h, msg.data(), (int)msg.size(), pdMS_TO_TICKS(15000)) == (int)msg.size();
}

bool send_binary(Client* c, const void* data, size_t len) {
    if (!c || !esp_websocket_client_is_connected(c->h)) return false;
    std::lock_guard<std::mutex> lk(c->send_mu);
    return esp_websocket_client_send_bin(c->h, static_cast<const char*>(data), (int)len, pdMS_TO_TICKS(15000)) ==
           (int)len;
}

void close(Client* c, bool graceful) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lk(c->mu);
        c->closing = true;
    }
    if (graceful && esp_websocket_client_is_connected(c->h)) esp_websocket_client_close(c->h, pdMS_TO_TICKS(1000));
    esp_websocket_client_destroy(c->h);
    vEventGroupDelete(c->eg);
    delete c;
}

}  // namespace ws
