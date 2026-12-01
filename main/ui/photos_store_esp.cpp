#include <stddef.h>
#include <string>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_spiffs.h"

static const char* TAG = "photos";

namespace photos {

bool open_storage(const std::string& dir, std::string* out_dir) {
    (void)dir;
    esp_vfs_spiffs_conf_t conf{};
    conf.base_path = "/photos";
    conf.partition_label = "photos";
    conf.max_files = 3;
    conf.format_if_mount_failed = true;  // first boot with the partition: formats it (a few seconds, once)
    const esp_err_t e = esp_vfs_spiffs_register(&conf);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "no picture storage (%s): flash over USB once to keep pictures across restarts",
                 esp_err_to_name(e));
        return false;
    }
    *out_dir = "/photos";
    return true;
}

// The whole partition, not file by file: SPIFFS only marks a deleted file's pages. The next boot formats it.
void erase_storage(const std::string&) {
    esp_vfs_spiffs_unregister("photos");
    const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "photos");
    const esp_err_t e = p ? esp_partition_erase_range(p, 0, p->size) : ESP_ERR_NOT_FOUND;
    if (e != ESP_OK) ESP_LOGE(TAG, "erasing the pictures: %s", esp_err_to_name(e));
}

bool storage_has_room(size_t bytes) {
    size_t total = 0, used = 0;
    if (esp_spiffs_info("photos", &total, &used) != ESP_OK) return false;
    return used + bytes + bytes / 8 + 4096 < total;  // SPIFFS needs slack to stay healthy
}

}  // namespace photos
