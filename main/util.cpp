#include "util.h"

#include <cstdio>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_random.h"

namespace {

const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void block(uint32_t h[8], const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
}

const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string encode(const uint8_t* d, size_t n, bool url) {
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        const int chars = i + 2 < n ? 4 : (i + 1 < n ? 3 : 2);
        for (int k = 0; k < 4; k++) {
            if (k < chars) {
                char c = B64[(v >> (18 - 6 * k)) & 63];
                if (url && c == '+') c = '-';
                if (url && c == '/') c = '_';
                out += c;
            } else if (!url) {
                out += '=';
            }
        }
    }
    return out;
}

}  // namespace

namespace util {

void sha256(const void* data, size_t len, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t* p = (const uint8_t*)data;
    size_t i = 0;
    for (; i + 64 <= len; i += 64) block(h, p + i);
    uint8_t tail[128] = {};
    size_t rem = len - i;
    memcpy(tail, p + i, rem);
    tail[rem] = 0x80;
    size_t tl = rem + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) tail[tl - 1 - k] = (uint8_t)(bits >> (8 * k));
    block(h, tail);
    if (tl == 128) block(h, tail + 64);
    for (int k = 0; k < 8; k++) {
        out[k * 4] = h[k] >> 24;
        out[k * 4 + 1] = h[k] >> 16;
        out[k * 4 + 2] = h[k] >> 8;
        out[k * 4 + 3] = h[k];
    }
}

void hmac_sha256(const void* key, size_t key_len, const void* data, size_t len, uint8_t out[32]) {
    uint8_t k[64] = {};
    if (key_len > 64) sha256(key, key_len, k);
    else if (key_len) memcpy(k, key, key_len);
    std::string inner(64 + len, '\0'), outer(64 + 32, '\0');
    for (int i = 0; i < 64; i++) {
        inner[i] = (char)(k[i] ^ 0x36);
        outer[i] = (char)(k[i] ^ 0x5c);
    }
    if (len) memcpy(&inner[64], data, len);
    sha256(inner.data(), inner.size(), (uint8_t*)&outer[64]);
    sha256(outer.data(), outer.size(), out);
}

void hkdf_sha256(const void* ikm, size_t ikm_len, const void* salt, size_t salt_len, const void* info, size_t info_len,
                 uint8_t* out, size_t out_len) {
    uint8_t prk[32], t[32];
    hmac_sha256(salt, salt_len, ikm, ikm_len, prk);  // an empty salt is 32 zero bytes: the same key once padded
    std::string block;                                // T(n-1) | info | n
    uint8_t n = 1;
    for (size_t done = 0; done < out_len; n++) {
        block.append((const char*)info, info_len);
        block.push_back((char)n);
        hmac_sha256(prk, sizeof(prk), block.data(), block.size(), t);
        const size_t take = out_len - done < sizeof(t) ? out_len - done : sizeof(t);
        memcpy(out + done, t, take);
        done += take;
        block.assign((const char*)t, sizeof(t));
    }
}

std::string base64url(const uint8_t* data, size_t len) { return encode(data, len, true); }
std::string base64(const uint8_t* data, size_t len) { return encode(data, len, false); }

bool base64_decode(const std::string& in, std::string* out) { return base64_decode(in.data(), in.size(), out); }

bool base64_decode(const char* in, size_t len, std::string* out) {
    out->clear();
    out->reserve(len * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        const char c = in[i];
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=' || c == '\n' || c == '\r') continue;
        else return false;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out->push_back((char)((acc >> bits) & 0xFF));
        }
    }
    return true;
}

size_t room() {
    constexpr size_t SPARE = 32 * 1024;
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    return largest > SPARE ? largest - SPARE : 0;
}

void random_bytes(uint8_t* out, size_t len) { esp_fill_random(out, len); }

std::string uuid4() {
    uint8_t b[16];
    random_bytes(b, sizeof(b));
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    char s[37];
    snprintf(s, sizeof(s), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
             b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return s;
}

}  // namespace util
