#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

void telemnyx_nvs_init();
esp_err_t telemnyx_nvs_commit();
void telemnyx_nvs_close();

esp_err_t write_u32_to_nvs(const char *key, uint32_t value);
esp_err_t read_u32_from_nvs(const char *key, uint32_t *value);
esp_err_t write_string_to_nvs(const char *key, const char *value);
esp_err_t read_string_from_nvs(const char *key, char *value, size_t max_len);
esp_err_t read_blob_from_nvs(const char *key, uint8_t *value, size_t max_len, size_t *len);

// device state (nvs_state partition): boot_id, seq_ceil, runtime config.
esp_err_t write_u32_to_state(const char *key, uint32_t value);
esp_err_t read_u32_from_state(const char *key, uint32_t *value);

void delete_from_nvs(const char *key);
