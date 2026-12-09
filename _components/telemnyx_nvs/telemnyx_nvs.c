#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "telemnyx_nvs.h"

const char *TAG = "telemnyx_nvs";

nvs_handle_t my_handle;

esp_err_t telemnyx_nvs_commit() {
    esp_err_t err = nvs_commit(my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) committing NVS changes!", esp_err_to_name(err));
    }

    return err;
}

void telemnyx_nvs_close() {
    nvs_close(my_handle);
}

// STYLE-DEVIATION: helpers return esp_err_t and read into caller buffers, so callers
// can tell a failed write (e.g. seq_ceil) or a missing key from a real value.
esp_err_t write_u32_to_nvs(const char *key, uint32_t value) {
    esp_err_t err = nvs_set_u32(my_handle, key, value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) writing u32 for key: %s", esp_err_to_name(err), key);
        return err;
    }

    return telemnyx_nvs_commit();
}

esp_err_t read_u32_from_nvs(const char *key, uint32_t *value) {
    esp_err_t err = nvs_get_u32(my_handle, key, value);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "No u32 value found for key: %s", key);
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) reading u32 for key: %s", esp_err_to_name(err), key);
    }

    return err;
}

// STYLE-DEVIATION: never log the value; some keys hold secrets (wifi_pass, secret).
esp_err_t write_string_to_nvs(const char *key, const char *value) {
    esp_err_t err = nvs_set_str(my_handle, key, value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) writing string for key: %s", esp_err_to_name(err), key);
        return err;
    }

    return telemnyx_nvs_commit();
}

// max_len includes the terminating NUL. value is always NUL-terminated on return.
esp_err_t read_string_from_nvs(const char *key, char *value, size_t max_len) {
    size_t len = max_len;
    esp_err_t err = nvs_get_str(my_handle, key, value, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "No string value found for key: %s", key);
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) reading string for key: %s", esp_err_to_name(err), key);
    }

    if (err != ESP_OK && max_len > 0) {
        value[0] = 0;
    }

    return err;
}

//void write_blob_to_nvs(const char *key, const char *value) {
//
//
//}
//void *read_blob_from_nvs(const char *key) {
//
//
//};

void delete_from_nvs(const char *key) {
    esp_err_t err = nvs_erase_key(my_handle, key);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to delete key: %s", key);
    }

    telemnyx_nvs_commit();
}

void wipe_nvs() {
    nvs_flash_erase();
    telemnyx_nvs_commit();
}


// TODO: NVS ENCRYPTION

void telemnyx_nvs_init() {
    // Initialize NVS
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS partition was truncated and needs to be erased
        // Retry nvs_flash_init
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    // Open NVS handle
    ESP_LOGI(TAG, "\nOpening Non-Volatile Storage (NVS) handle...");
    err = nvs_open("storage", NVS_READWRITE, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return;
    }
}
