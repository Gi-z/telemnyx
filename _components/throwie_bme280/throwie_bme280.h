#pragma once

#include "esp_err.h"

void init_bme280();

esp_err_t read_temperature(float *temperature);
esp_err_t read_humidity(float *humidity);
esp_err_t read_pressure(float *pressure);
