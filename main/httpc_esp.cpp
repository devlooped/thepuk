#include <strings.h>

#include <algorithm>
#include <cstdlib>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "httpc.h"

static const char* TAG = "httpc";

namespace {

constexpr int IDLE_MS = 200;
constexpr int CHUNK = 4096;

esp_err_t on_event(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->user_data) {
        auto* r = static_cast<httpc::Response*>(e->user_data);
        if (!strcasecmp(e->header_key, "content-type")) r->content_type = e->header_value;
        else if (!strcasecmp(e->header_key, "set-cookie") && r->set_cookies.size() < 16) r->set_cookies.push_back(e->header_value);
    }
    return ESP_OK;
}

}  // namespace

namespace httpc {

int perform(const Request& req, Response* resp, const DataFn& on_data, const IdleFn& on_idle) {
    Response local;
    if (!resp) resp = &local;
    *resp = Response{};

    esp_http_client_config_t cfg = {};
    cfg.url = req.url.c_str();
    cfg.timeout_ms = req.timeout_ms;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = CHUNK;
    cfg.buffer_size_tx = 4096;  // bearer tokens make for long headers
    cfg.event_handler = on_event;
    cfg.user_data = resp;
    cfg.keep_alive_enable = true;
    cfg.disable_auto_redirect = false;
    if (req.method == "POST") cfg.method = HTTP_METHOD_POST;
    else if (req.method == "PUT") cfg.method = HTTP_METHOD_PUT;
    else if (req.method == "DELETE") cfg.method = HTTP_METHOD_DELETE;
    else cfg.method = HTTP_METHOD_GET;

    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    for (const auto& h : req.headers) esp_http_client_set_header(c, h.first.c_str(), h.second.c_str());

    int rc = -1;
    char* buf = nullptr;
    do {
        if (esp_http_client_open(c, (int)req.body.size()) != ESP_OK) {
            ESP_LOGW(TAG, "connect failed: %s", for_log(req.url).c_str());
            break;
        }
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
            ESP_LOGW(TAG, "no response headers");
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
    esp_http_client_cleanup(c);
    return rc;
}

}  // namespace httpc
