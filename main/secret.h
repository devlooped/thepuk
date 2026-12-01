#pragma once

// Secrets at rest: API keys, sign-in tokens and Wi-Fi passwords are stored encrypted in NVS.
// On ESP32-S3, the key is derived by the HMAC peripheral from a per-device eFuse key burned once on first boot
// (firmware can use that key via hardware HMAC without ever reading raw key bytes).
//
// A stored value is either sealed ("enc1:" + base64 of nonce, tag and ciphertext) or plain (written by a firmware from
// before this). open() takes both, so each value is moved over on its own (read plain, write sealed) and a power cut in
// between loses nothing.

#include <stdint.h>
#include <string>

namespace secret {

// After nvs_flash_init(), before anything reads a secret. Makes sure the puck's key exists (burning it on first boot)
// and derives the encryption key. False when it can't (then seal() returns its input unchanged and logs once).
bool init();
bool ready();

// "" stays "". Otherwise the sealed form, to store in place of `plain`.
std::string seal(const std::string& plain);
// The plain value of a stored one, sealed or not. False when it is sealed and can't be opened (another puck's, or
// corrupted): *plain is then "".
bool open(const std::string& stored, std::string* plain);
bool sealed(const std::string& stored);

// A value only this puck can make, the same after a factory reset and a re-flash: HMAC-SHA256 of `label` under the
// puck's own key. Each use takes a label of its own ("thepuk-id-v1"). False without the key (it couldn't be burned).
bool derive(const char* label, uint8_t out[32]);

}  // namespace secret
