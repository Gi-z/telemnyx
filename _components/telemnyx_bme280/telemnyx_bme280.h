#pragma once

#include "esp_err.h"

esp_err_t init_bme280();

// one forced-mode measurement of all three. tries init_bme280() again if needed.
esp_err_t read_bme280(float *temperature, float *humidity, float *pressure);

esp_err_t read_temperature(float *temperature);
esp_err_t read_humidity(float *humidity);
esp_err_t read_pressure(float *pressure);
