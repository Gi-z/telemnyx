#include "esp_littlefs.h"
#include "esp_log.h"
#include "store.h"

const char *STORE_TAG = "store";

esp_err_t store_mount(const char *base_path, const char *partition_label) {
    esp_vfs_littlefs_conf_t conf = {
        .base_path = base_path,
        .partition_label = partition_label,
        .format_if_mount_failed = true, // first boot, or a damaged filesystem
        .dont_mount = false
    };

    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(
            STORE_TAG,
            "Error (%s) mounting LittleFS. label=%s",
            esp_err_to_name(err),
            partition_label
        );
        return err;
    }

    size_t total_bytes = 0;
    size_t used_bytes = 0;
    esp_littlefs_info(partition_label, &total_bytes, &used_bytes);
    ESP_LOGI(
        STORE_TAG,
        "LittleFS mounted. path=%s total_kb=%u used_kb=%u",
        base_path,
        (unsigned) (total_bytes / 1024),
        (unsigned) (used_bytes / 1024)
    );

    return ESP_OK;
}
