#include "secret.h"

#include <atomic>
#include <cstring>
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/gcm.h"
#include "util.h"

static const char* TAG = "secret";

namespace secret {

bool derive_device_key(const char* label, uint8_t out[32]);

namespace {

// "enc1:" + base64(nonce | tag | ciphertext). The prefix is also the AES-GCM associated data, so a value sealed by a
// later format can't be read as this one.
const char PREFIX[] = "enc1:";
constexpr size_t PREFIX_LEN = sizeof(PREFIX) - 1;
constexpr size_t NONCE = 12, TAG_LEN = 16;
// What the HMAC is taken of: the AES-256 key is HMAC-SHA256(the puck's key, LABEL). A new label is a new key.
const char LABEL[] = "thepuk-secrets-v1";

uint8_t s_key[32];
std::atomic<bool> s_ready{false};
std::atomic<bool> s_told{false};  // seal() without a key: logged once

bool derive_key() { return derive_device_key(LABEL, s_key); }


// AES-256-GCM in one go. A fresh context per call: seal() and open() are safe from any task.
bool gcm(bool encrypt, const uint8_t* nonce, const uint8_t* in, size_t len, uint8_t* out, uint8_t* tag) {
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int r = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, s_key, 256);
    if (r == 0) {
        r = encrypt ? mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, len, nonce, NONCE, (const uint8_t*)PREFIX,
                                                PREFIX_LEN, in, out, TAG_LEN, tag)
                    : mbedtls_gcm_auth_decrypt(&g, len, nonce, NONCE, (const uint8_t*)PREFIX, PREFIX_LEN, tag, TAG_LEN,
                                               in, out);
    }
    mbedtls_gcm_free(&g);
    return r == 0;
}

}  // namespace

bool init() {
    if (s_ready) return true;
    const bool ok = derive_key();
    if (!ok) memset(s_key, 0, sizeof s_key);
    s_ready = ok;
    return ok;
}

bool ready() { return s_ready; }

bool derive(const char* label, uint8_t out[32]) {
    // Never the label of the encryption key: that would hand out the key itself.
    return s_ready && strcmp(label, LABEL) != 0 && derive_device_key(label, out);
}

bool sealed(const std::string& stored) { return stored.compare(0, PREFIX_LEN, PREFIX) == 0; }

std::string seal(const std::string& plain) {
    if (plain.empty()) return plain;
    if (!s_ready) {
        if (!s_told.exchange(true)) ESP_LOGE(TAG, "no key: secrets are stored as they are");
        return plain;
    }
    // nonce | tag | ciphertext. A random nonce per seal: 96 bits, and a puck seals a few values a day at most.
    std::string raw(NONCE + TAG_LEN + plain.size(), '\0');
    uint8_t* p = (uint8_t*)raw.data();
    esp_fill_random(p, NONCE);
    if (!gcm(true, p, (const uint8_t*)plain.data(), plain.size(), p + NONCE + TAG_LEN, p + NONCE)) {
        ESP_LOGE(TAG, "sealing failed: stored as it is");
        return plain;
    }
    return PREFIX + util::base64(p, raw.size());
}

bool open(const std::string& stored, std::string* plain) {
    plain->clear();
    if (!sealed(stored)) {
        *plain = stored;  // written before values were sealed (or "")
        return true;
    }
    std::string raw;
    if (!s_ready || !util::base64_decode(stored.substr(PREFIX_LEN), &raw) || raw.size() < NONCE + TAG_LEN) return false;
    uint8_t* p = (uint8_t*)raw.data();
    const size_t len = raw.size() - NONCE - TAG_LEN;
    std::string out(len, '\0');
    // Another puck's value (or one from a firmware with another LABEL), or a damaged one: the tag doesn't match.
    if (!gcm(false, p, p + NONCE + TAG_LEN, len, (uint8_t*)out.data(), p + NONCE)) return false;
    *plain = std::move(out);
    return true;
}

}  // namespace secret
