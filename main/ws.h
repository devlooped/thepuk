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
// call engine answered a service's pings from here took no more calls: realtime.cpp, el_is_ping). Don't write flash
// from it either (settings, files), nor from the two below: on the puck that task's stack is in PSRAM (ws_esp.cpp).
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
};

// Blocks until the handshake completes. Returns nullptr (and *err) on failure.
Client* open(const Options& opt, OnText on_text, OnClose on_close, std::string* err);
bool send_text(Client* c, const std::string& msg);  // thread-safe
bool send_binary(Client* c, const void* data, size_t len);  // thread-safe
// A WebSocket ping with this number in it (not 0); pong() is the number of the last such ping the server answered
// (0: none yet). A server answers a ping in its place among the messages, so the answer says the server has all that
// was sent before it: the socket taking a message only says it is in the puk's own buffer, which on a link that
// stalls holds seconds of a call's audio. false: not sent (the simulator's socket has no pings to send).
bool ping(Client* c, uint32_t number);
uint32_t pong(Client* c);
// A number for this socket that no other socket gets (0 for none), for abort_send().
uint32_t id(Client* c);
// From any task: a send of that socket which is waiting on the link gives up now, and the connection drops with it as
// after a send that timed out (the send returns false; the socket is still to be closed). Nothing happens when no send
// is under way, or the socket is closed already. For a hang-up: on a link that stalls a send waits up to 15 s, and
// whoever sends is the one that would close. (Device; the simulator's sends don't wait.)
void abort_send(uint32_t id);
// For the test console: on, a send that waits is not given up, and a read on a socket that was just closed waits out
// the read timeout as the client's own does (to compare, on the same firmware).
void test_plain(bool on);
bool test_plain();
// Blocks; no callbacks run after it returns; frees c. graceful: send a close frame and wait (up to 1 s) for the
// server to close, else just drop the connection (switching calls: nobody needs the goodbye).
void close(Client* c, bool graceful = true);

}  // namespace ws
