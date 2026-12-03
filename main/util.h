#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

// Small self-contained crypto and encoding helpers.
namespace util {

void sha256(const void* data, size_t len, uint8_t out[32]);
// HMAC-SHA256 (RFC 2104) and HKDF with it (RFC 5869: extract, then expand to out_len bytes, at most 8160).
void hmac_sha256(const void* key, size_t key_len, const void* data, size_t len, uint8_t out[32]);
void hkdf_sha256(const void* ikm, size_t ikm_len, const void* salt, size_t salt_len, const void* info, size_t info_len,
                 uint8_t* out, size_t out_len);
std::string base64url(const uint8_t* data, size_t len);  // no padding
std::string base64(const uint8_t* data, size_t len);
bool base64_decode(const std::string& in, std::string* out);  // standard or url alphabet, padding optional
bool base64_decode(const char* in, size_t len, std::string* out);
// PSRAM's largest free piece, less a spare for whatever else runs meanwhile (0: none to give). Asked before an
// allocation that can be big where memory may be short: one that fails restarts the puck, and its caller can take
// less, wait or do without.
size_t room();
void random_bytes(uint8_t* out, size_t len);
std::string uuid4();

}  // namespace util
