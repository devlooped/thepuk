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

}  // namespace portal
