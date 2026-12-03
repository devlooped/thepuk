#pragma once

// Minimal blocking HTTPS client with streamed responses.

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace httpc {

struct Request {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int timeout_ms = 20000;  // connect + response headers
    // The TLS session with this host is kept for the next request to it that asks the same: that one skips most of
    // the handshake (a second or more on a weak link). For a host asked again and again where the wait shows (the
    // token of a call). One host's session is kept, the last one's.
    bool keep_tls = false;
};

struct Response {
    int status = 0;
    std::string content_type;
    long long length = -1;  // Content-Length, -1 if the server sent none (chunked)
    std::vector<std::string> set_cookies;  // each Set-Cookie header, whole ("name=value; Path=/; ...")
    std::string location;  // the Location header, as sent ("" if none)
};

// A URL for the log: without its query, which may carry credentials (presigned S3 links do).
inline std::string for_log(const std::string& url) { return url.substr(0, url.find('?')); }

// Return false to abort the request.
using DataFn = std::function<bool(const char* data, size_t len)>;
using IdleFn = std::function<bool()>;

// Runs the request and streams the response body to on_data. on_idle is called about every 200 ms while waiting
// for body data (never before the headers arrive). Returns the HTTP status, or a negative value on transport
// errors / abort.
int perform(const Request& req, Response* resp, const DataFn& on_data, const IdleFn& on_idle = nullptr);

// Buffers the whole body (up to max bytes). Returns -4 when the body is larger than max or there isn't the memory
// to hold it: the request is dropped instead of the allocation aborting the firmware (no C++ exceptions).
constexpr int TOO_LARGE = -4;
int fetch(const Request& req, std::string* body, Response* resp = nullptr, size_t max = 512 * 1024);

// What fetch() does with each piece: appends it to a body that's being buffered, growing it here so that running out
// of memory is a false return and not an abort. length: the response's Content-Length (-1 unknown), reserved at once.
// False (with a warning naming what) when the body would pass max or there isn't the memory for it.
bool append(std::string* body, const char* data, size_t n, size_t max, long long length, const std::string& what);

}  // namespace httpc
