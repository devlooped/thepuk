#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include "esp_err.h"
#include "esp_http_server.h"
#include "net.h"

// Setup portal web server: serves web/portal.html and its JSON API (/api/...).
namespace portal {

void start(const net::Callbacks& cb, uint16_t port = 80);
uint16_t port();

// The SHA-256 of the setup page this firmware serves, in lowercase hex (used for ETag caching).
const std::string& page_sha256();

// Helpers shared with portal route extensions.
std::string peer_address(httpd_req_t* req);
bool header_has(httpd_req_t* req, const char* field, const char* token);
bool read_body(httpd_req_t* req, std::string& out, size_t max = 24 * 1024);
esp_err_t send_json(httpd_req_t* req, const std::string& body);
esp_err_t send_error(httpd_req_t* req, const char* status, const char* msg);
// The access gate keeps the puck's configuration closed (ext::gate_blocks_config): answers 403 with why, in *result.
// For every route that changes it, except the Wi-Fi's, which must work before the gate can be passed.
bool refuse_config(httpd_req_t* req, esp_err_t* result);

// The settings lock (doc/settings-lock.md). While it's on, a request needs the PIN's session (`s` in its query) and a
// way nobody else on the Wi-Fi can read (ext::portal_trusted), but for Open routes, and Wifi routes when guests can
// change the Wi-Fi. Extensions' routes call allowed() first and answer refuse() when it says no.
enum class Need { Open, Wifi, Owner };
bool allowed(httpd_req_t* req, Need need);
bool owner(httpd_req_t* req);  // the lock is off, or this request has the PIN's session
esp_err_t refuse(httpd_req_t* req);

}  // namespace portal
