#include <strings.h>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "httpc.h"
#include "net.h"

static const char* TAG = "httpc";

namespace {

constexpr int IDLE_MS = 200;
constexpr int CHUNK = 4096;
constexpr int TX_BUF = 6144;

struct EventCtx {
    httpc::Response* resp;
    const httpc::Request* req;
};

esp_err_t on_event(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->user_data) {
        auto* ctx = static_cast<EventCtx*>(e->user_data);
        httpc::Response* r = ctx->resp;
        if (!strcasecmp(e->header_key, "content-type")) r->content_type = e->header_value;
        else if (!strcasecmp(e->header_key, "set-cookie") && r->set_cookies.size() < 16) r->set_cookies.push_back(e->header_value);
        else if (!strcasecmp(e->header_key, "location")) r->location = e->header_value;
        if (ctx->req && r->headers.size() < 32) {
            for (const auto& want : ctx->req->response_headers) {
                if (!strcasecmp(e->header_key, want.c_str())) {
                    r->headers.emplace_back(e->header_key, e->header_value);
                    break;
                }
            }
        }
    }
    return ESP_OK;
}

// Request::keep_tls: the client of the last such request stays, closed, with its TLS session, for the next one to
// the same host (the session lives in the client: ESP-IDF has no other place for it). One at a time: a request that
// finds it taken, or kept for another host, makes its own.
std::mutex s_kept_mu;
esp_http_client_handle_t s_kept = nullptr;
std::string s_kept_host;
bool s_kept_busy = false;

std::string host_of(const std::string& url) {
    const size_t a = url.find("://");
    if (a == std::string::npos) return "";
    const size_t b = url.find_first_of("/?", a + 3);
    return url.substr(0, b);  // with the scheme (and a port, if any)
}

}  // namespace

namespace httpc {

int perform(const Request& req, Response* resp, const DataFn& on_data, const IdleFn& on_idle) {
    Response local;
    if (!resp) resp = &local;
    *resp = Response{};
    resp->location.clear();
    resp->set_cookies.clear();
    resp->headers.clear();
    // Before net::start() a socket would be an assert in lwIP: a failed request instead, which its caller retries.
    if (!net::started()) {
        ESP_LOGW(TAG, "the network isn't started yet: %s", for_log(req.url).c_str());
        return -1;
    }

    EventCtx ctx{resp, &req};
    const int rx_buf = std::max(CHUNK, req.rx_buffer);
    const bool can_keep = req.keep_tls && req.rx_buffer <= CHUNK;

    esp_http_client_config_t cfg = {};
    cfg.url = req.url.c_str();
    cfg.timeout_ms = req.timeout_ms;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = rx_buf;
    cfg.buffer_size_tx = TX_BUF;  // long headers and query strings
    cfg.event_handler = on_event;
    cfg.user_data = &ctx;
    cfg.keep_alive_enable = true;
    cfg.disable_auto_redirect = false;
    if (req.method == "POST") cfg.method = HTTP_METHOD_POST;
    else if (req.method == "PUT") cfg.method = HTTP_METHOD_PUT;
    else if (req.method == "DELETE") cfg.method = HTTP_METHOD_DELETE;
    else cfg.method = HTTP_METHOD_GET;

#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    cfg.save_client_session = can_keep;
#endif
    esp_http_client_handle_t c = nullptr;
    bool kept = false;  // c is (or becomes) the kept client
    const std::string host = can_keep ? host_of(req.url) : "";
    if (!host.empty()) {
        std::lock_guard<std::mutex> lk(s_kept_mu);
        if (!s_kept_busy) {
            if (s_kept && s_kept_host != host) {
                esp_http_client_cleanup(s_kept);
                s_kept = nullptr;
            }
            if (s_kept) {  // the last request's, with its session: as a new one
                esp_http_client_set_url(s_kept, req.url.c_str());
                esp_http_client_set_method(s_kept, cfg.method);
                esp_http_client_set_timeout_ms(s_kept, req.timeout_ms);
                esp_http_client_set_user_data(s_kept, &ctx);
                esp_http_client_delete_all_headers(s_kept);
                // That took the headers esp_http_client_init() set too, and set_url() sets Host again only for a
                // new host: put them back, or the request goes out without a Host (a 400 from most servers).
                esp_http_client_set_header(s_kept, "Host", host.substr(host.find("://") + 3).c_str());
                esp_http_client_set_header(s_kept, "User-Agent", "ESP32 HTTP Client/1.0");
                c = s_kept;
            }
            s_kept_busy = kept = true;
        }
    }
    const bool again = c != nullptr;  // a kept client, with the last request's TLS session
    if (!c) c = esp_http_client_init(&cfg);
    if (!c) {
        if (kept) {
            std::lock_guard<std::mutex> lk(s_kept_mu);
            s_kept_busy = false;
        }
        return -1;
    }
    for (const auto& h : req.headers) esp_http_client_set_header(c, h.first.c_str(), h.second.c_str());

    int rc = -1;
    char* buf = nullptr;
    const int64_t t0 = esp_timer_get_time();
    do {
        if (esp_http_client_open(c, (int)req.body.size()) != ESP_OK) {
            ESP_LOGW(TAG, "connect failed after %lld ms%s: %s", (long long)((esp_timer_get_time() - t0) / 1000),
                     again ? " (a kept TLS session)" : "", for_log(req.url).c_str());
            break;
        }
        const int64_t t_open = esp_timer_get_time();
        size_t off = 0;
        bool ok = true;
        while (off < req.body.size()) {
            int w = esp_http_client_write(c, req.body.data() + off, (int)std::min<size_t>(CHUNK, req.body.size() - off));
            if (w <= 0) {
                ok = false;
                break;
            }
            off += w;
        }
        if (!ok) {
            ESP_LOGW(TAG, "write failed");
            break;
        }
        if (esp_http_client_fetch_headers(c) < 0) {
            ESP_LOGW(TAG, "no response headers: connected in %lld ms%s, waited %lld ms", (long long)((t_open - t0) / 1000),
                     again ? " (a kept TLS session)" : "", (long long)((esp_timer_get_time() - t_open) / 1000));
            break;
        }
        resp->status = esp_http_client_get_status_code(c);
        if (!esp_http_client_is_chunked_response(c)) resp->length = esp_http_client_get_content_length(c);
        esp_http_client_set_timeout_ms(c, IDLE_MS);
        buf = (char*)malloc(CHUNK);
        if (!buf) break;
        rc = resp->status;
        while (true) {
            int n = esp_http_client_read(c, buf, CHUNK);
            if (n == -ESP_ERR_HTTP_EAGAIN) {
                if (on_idle && !on_idle()) {
                    rc = -2;
                    break;
                }
                continue;
            }
            if (n < 0) {
                rc = -3;
                break;
            }
            if (n == 0) {
                if (!esp_http_client_is_complete_data_received(c)) rc = -3;
                break;
            }
            if (!on_data(buf, (size_t)n)) {
                rc = -2;
                break;
            }
        }
    } while (false);
    free(buf);
    esp_http_client_close(c);
    if (kept && rc >= 0) {
        std::lock_guard<std::mutex> lk(s_kept_mu);
        s_kept = c;
        s_kept_host = host;
        s_kept_busy = false;
    } else if (kept) {  // a client that failed isn't kept: the next request makes a new one
        esp_http_client_cleanup(c);
        std::lock_guard<std::mutex> lk(s_kept_mu);
        if (s_kept == c) s_kept = nullptr;
        s_kept_busy = false;
    } else {
        esp_http_client_cleanup(c);
    }
    return rc;
}

}  // namespace httpc
