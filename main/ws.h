#pragma once

// Minimal WebSocket client for text and optional binary messages.

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace ws {

struct Client;

// Called on the client's own task/thread with each complete text message. Don't send from it: on a link that stalls
// a send waits for room in the socket, on the client's task, and close() waits for that task to stop (a puck whose
// call engine answered a service's pings from here took no more calls: realtime.cpp, el_is_ping).
using OnText = std::function<void(std::string&& msg)>;
// Called once when the connection drops or the server closes it (not after close()).
using OnClose = std::function<void(int code, const std::string& reason)>;
// Called on the same task/thread with each complete binary message.
using OnBinary = std::function<void(const uint8_t* data, size_t len)>;

struct Options {
    std::string url;  // wss://...
    std::vector<std::pair<std::string, std::string>> headers;
    std::string subprotocol;  // Sec-WebSocket-Protocol
    int timeout_ms = 10000;   // connect + handshake
    // Once open, how long a read or send may stall before the socket counts as dead (device; the ping-pong timeout
    // catches a dead link). At 10 s a puck at -89 dBm lost a call mid-reply: the link stalled partway through a TLS
    // record, the socket's receive timeout ran out, and mbedTLS treats that as a failed read.
    int io_timeout_ms = 30000;
    OnBinary on_binary;  // empty: binary messages are dropped
    // The client's task takes its stack from PSRAM (device), for a socket that stays open beside others: a task's
    // stack is 8 KB of internal RAM in one piece otherwise, which a second socket may not find. The callbacks run on
    // that stack, so they must never write flash.
    bool psram_stack = false;
};

// Blocks until the handshake completes. Returns nullptr (and *err) on failure.
Client* open(const Options& opt, OnText on_text, OnClose on_close, std::string* err);
bool send_text(Client* c, const std::string& msg);  // thread-safe
bool send_binary(Client* c, const void* data, size_t len);  // thread-safe
// Blocks; no callbacks run after it returns; frees c. graceful: send a close frame and wait (up to 1 s) for the
// server to close, else just drop the connection (switching calls: nobody needs the goodbye).
void close(Client* c, bool graceful = true);

}  // namespace ws
