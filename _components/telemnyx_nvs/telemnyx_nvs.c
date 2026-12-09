#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "telemnyx_nvs.h"

const char *TAG = "telemnyx_nvs";

#define STATE_PARTITION "nvs_state"
#define STATE_NAMESPACE "state"

// provisioning (nvs partition, written by gen_nvs.py) and device state (nvs_state partition,
// written by the firmware). kept apart so re-flashing nvs.bin never resets boot_id or seq_ceil.
nvs_handle_t my_handle;
nvs_handle_t state_handle;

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

// reads a blob of up to max_len bytes. *len is set to its real size.
esp_err_t read_blob_from_nvs(const char *key, uint8_t *value, size_t max_len, size_t *len) {
    *len = max_len;
    esp_err_t err = nvs_get_blob(my_handle, key, value, len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "No blob value found for key: %s", key);
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) reading blob for key: %s", esp_err_to_name(err), key);
    }

    if (err != ESP_OK) {
        *len = 0;
    }

    return err;
}

esp_err_t write_u32_to_state(const char *key, uint32_t value) {
    esp_err_t err = nvs_set_u32(state_handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(state_handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) writing state u32 for key: %s", esp_err_to_name(err), key);
    }

    return err;
}

esp_err_t read_u32_from_state(const char *key, uint32_t *value) {
    esp_err_t err = nvs_get_u32(state_handle, key, value);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "No state u32 value found for key: %s", key);
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) reading state u32 for key: %s", esp_err_to_name(err), key);
    }

    return err;
}

void delete_from_nvs(const char *key) {
    esp_err_t err = nvs_erase_key(my_handle, key);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to delete key: %s", key);
    }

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
    err = nvs_open("tlm", NVS_READWRITE, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening NVS handle!", esp_err_to_name(err));
        return;
    }

    // device state partition. erased only if it can't be read (first boot after the partition
    // table changed, or corruption), which loses boot_id and seq_ceil, so that is logged loudly.
    err = nvs_flash_init_partition(STATE_PARTITION);
    if (err != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Error (%s) reading %s. Erasing it. boot_id and seq restart.",
            esp_err_to_name(err),
            STATE_PARTITION
        );
        ESP_ERROR_CHECK(nvs_flash_erase_partition(STATE_PARTITION));
        err = nvs_flash_init_partition(STATE_PARTITION);
    }
    ESP_ERROR_CHECK(err);

    err = nvs_open_from_partition(STATE_PARTITION, STATE_NAMESPACE, NVS_READWRITE, &state_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error (%s) opening state NVS handle!", esp_err_to_name(err));
    }
}
