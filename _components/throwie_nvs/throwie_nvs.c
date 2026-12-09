#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"

const char *TAG = "throwie_nvs";

nvs_handle_t my_handle;

typedef struct {
    nvs_type_t type;
    const char *str;
} type_str_pair_t;

static const type_str_pair_t type_str_pair[] = {
    {  NVS_TYPE_I8,   "i8"},
    {  NVS_TYPE_U8,   "u8"},
    { NVS_TYPE_U16,  "u16"},
    { NVS_TYPE_I16,  "i16"},
    { NVS_TYPE_U32,  "u32"},
    { NVS_TYPE_I32,  "i32"},
    { NVS_TYPE_U64,  "u64"},
    { NVS_TYPE_I64,  "i64"},
    { NVS_TYPE_STR,  "str"},
    {NVS_TYPE_BLOB, "blob"},
    { NVS_TYPE_ANY,  "any"},
};

static const size_t TYPE_STR_PAIR_SIZE = sizeof(type_str_pair) / sizeof(type_str_pair[0]);

static const char *type_to_str(nvs_type_t type) {
    for (int i = 0; i < TYPE_STR_PAIR_SIZE; i++) {
        const type_str_pair_t *p = &type_str_pair[i];
        if (p->type == type) {
            return p->str;
        }
    }

    return "Unknown";
}

void throwie_nvs_commit() {
    esp_err_t err = nvs_commit(my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to commit NVS changes!");
    }
}

void throwie_nvs_close() {
    nvs_close(my_handle);
}

void write_int_to_nvs(const char* key, int value) {
    // Store and read an integer value
    esp_err_t err = nvs_set_i32(my_handle, "key", value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to value for %s: %d", key, value);
    }

    throwie_nvs_commit();
}

int read_int_from_nvs(const char* key) {
    int32_t value = 0;
    esp_err_t err = nvs_get_i32(my_handle, key, &value);
    switch (err) {
        case ESP_OK:
            return value;
            break;
        case ESP_ERR_NVS_NOT_FOUND:
            ESP_LOGW(TAG, "No int value found for key: %s", key);
            return -1;
            break;
        default:
            ESP_LOGE(TAG, "Error (%s) reading int for key: %s", esp_err_to_name(err), key);
            return -1;
    }
}

void write_string_to_nvs(const char *key, const char *value) {
    esp_err_t err = nvs_set_str(my_handle, key, value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to write string with key: %s value: %s", key, value);
    }

    throwie_nvs_commit();
}

char *read_string_from_nvs(const char *key) {
    size_t required_size = 0;
    esp_err_t err = nvs_get_str(my_handle, key, NULL, &required_size);
    if (err == ESP_OK) {
        char* value = malloc(required_size);
        err = nvs_get_str(my_handle, key, value, &required_size);
        if (err == ESP_OK) {
            return value;
        }
        free(value);
    }

    return "NONE";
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

    throwie_nvs_commit();
}

void wipe_nvs() {
    nvs_flash_erase();
    throwie_nvs_commit();
}


// TODO: NVS ENCRYPTION

void throwie_nvs_init() {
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
