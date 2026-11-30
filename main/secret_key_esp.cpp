#include <cstring>
#include "bootloader_random.h"
#include "esp_efuse.h"
#include "esp_hmac.h"
#include "esp_log.h"
#include "esp_random.h"

static const char* TAG = "secret";

namespace secret {

// The puck's own key: 256 random bits in an eFuse key block with purpose HMAC_UP, which only the HMAC peripheral can
// use. Burning it read-protects it (esp_efuse_write_key sets the block's read and write disables for HMAC purposes),
// so no firmware, this one included, can read it back: a flash dump of another puck, or of this one, opens nothing
// without the chip. Burned once, on the first boot of a firmware with this file, and kept for the life of the chip.
// The pattern of ESP-IDF's own NVS encryption with HMAC (components/nvs_sec_provider), without turning NVS
// encryption on: only the values in secret.h are sealed.
bool derive_device_key(const char* label, uint8_t out[32]) {
    esp_efuse_block_t blk = EFUSE_BLK_KEY_MAX;
    if (esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP, &blk)) {
        // Burned by an earlier boot (or by hand with espefuse). Burned by hand without its read protection, it gets
        // it now: a key firmware could read would be a key a flash-and-dump could read.
        if (!esp_efuse_get_key_dis_read(blk)) {
            esp_err_t e = esp_efuse_set_key_dis_read(blk);
            ESP_LOGW(TAG, "eFuse BLOCK_KEY%d (HMAC_UP) was readable; read protection: %s", (int)(blk - EFUSE_BLK_KEY0),
                     esp_err_to_name(e));
        }
    } else {
        blk = esp_efuse_find_unused_key_block();
        if (blk == EFUSE_BLK_KEY_MAX) {
            ESP_LOGE(TAG, "no free eFuse key block for the puck's key: secrets stay as they are");
            return false;
        }
        uint8_t k[32];
        // Nothing has the radio on yet (settings::init is the first thing app_main does), so the RNG takes its
        // entropy from the SAR ADC while bootloader_random is on, as nvs_sec_provider does.
        bootloader_random_enable();
        esp_fill_random(k, sizeof k);
        bootloader_random_disable();
        esp_err_t e = esp_efuse_write_key(blk, ESP_EFUSE_KEY_PURPOSE_HMAC_UP, k, sizeof k);
        memset(k, 0, sizeof k);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "burning the puck's key in eFuse BLOCK_KEY%d: %s", (int)(blk - EFUSE_BLK_KEY0),
                     esp_err_to_name(e));
            return false;
        }
        if (esp_efuse_get_key_purpose(blk) != ESP_EFUSE_KEY_PURPOSE_HMAC_UP) {
            ESP_LOGE(TAG, "eFuse BLOCK_KEY%d: the key's purpose didn't stick", (int)(blk - EFUSE_BLK_KEY0));
            return false;
        }
        ESP_LOGW(TAG, "the puck's key is burned in eFuse BLOCK_KEY%d (HMAC_UP, read-protected): for good",
                 (int)(blk - EFUSE_BLK_KEY0));
    }
    const hmac_key_id_t id = (hmac_key_id_t)(blk - EFUSE_BLK_KEY0);
    esp_err_t e = esp_hmac_calculate(id, label, strlen(label), out);
    if (e != ESP_OK) ESP_LOGE(TAG, "HMAC with eFuse BLOCK_KEY%d: %s", (int)id, esp_err_to_name(e));
    return e == ESP_OK;
}

}  // namespace secret
