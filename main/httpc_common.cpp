#include "httpc.h"

#include <algorithm>

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace httpc {

namespace {
const char* TAG = "httpc";
constexpr size_t SPARE = 64 * 1024;  // left free after growing a body, for whatever else runs meanwhile
}  // namespace

bool append(std::string* body, const char* data, size_t n, size_t max, long long length, const std::string& what) {
    const size_t need = body->size() + n;
    if (need > max || (length > 0 && (unsigned long long)length > max)) {
        ESP_LOGW(TAG, "%s: over %u KB (length %lld)", what.c_str(), (unsigned)(max / 1024), length);
        return false;
    }
    if (need > body->capacity()) {
        // Grown here, not by append: a failed allocation inside std::string aborts the firmware. The whole length at
        // once when the server gave it, else doubling. Growing copies, so the old block is still held meanwhile.
        const size_t want = length > 0 ? std::max(need, (size_t)length) : std::min(max, std::max(need, body->capacity() * 2));
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        if (largest < want + 1 + SPARE) {
            ESP_LOGW(TAG, "%s: no memory for %u KB (largest free block %u KB, %u KB free)", what.c_str(),
                     (unsigned)(want / 1024), (unsigned)(largest / 1024),
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_8BIT) / 1024));
            return false;
        }
        body->reserve(want);
    }
    body->append(data, n);
    return true;
}

int fetch(const Request& req, std::string* body, Response* resp, size_t max) {
    Response local;
    if (!resp) resp = &local;
    body->clear();
    bool too_large = false;
    const std::string what = for_log(req.url);
    const int rc = perform(req, resp, [&](const char* d, size_t n) {
        if (append(body, d, n, max, resp->length, what)) return true;
        too_large = true;
        return false;
    });
    if (too_large) {
        body->clear();
        body->shrink_to_fit();
        return TOO_LARGE;
    }
    return rc;
}

}  // namespace httpc
