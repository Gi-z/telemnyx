#include <stdbool.h>
#include <string.h>

#include "bme280.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "i2c_bus.h"

#define I2C_MASTER_SDA_IO GPIO_NUM_6
#define I2C_MASTER_SCL_IO GPIO_NUM_7
#define I2C_MASTER_FREQ_HZ 100000
#define I2C_MASTER_NUM I2C_NUM_0

#define BME280_UPDATE_INTERVAL 60000 // 1 min in ms

// TODO: measure the board's temperature offset. The C6 radio and regulator warm the BME280,
// so it reads high. Compare against a reference thermometer next to the sensor, after
// 30+ min warm-up, at room temp and in the fridge/freezer, with Wi-Fi reporting as normal.
// Then decide where the offset is applied (firmware vs backend) and correct RH with it.
// See docs/INVENTORY.md "Open TODOs".

const char *BME_TAG = "telemnyx_bme280";
bool IS_BME_CONNECTED = false;

bme280_handle_t bme280 = NULL;
TaskHandle_t BME280TaskHandle = NULL;

// STYLE-DEVIATION: reads return esp_err_t instead of 0.0 on failure. In a cold room
// a failed read reported as 0.0 C looks like a real reading.
esp_err_t read_temperature(float *temperature) {
    vTaskDelay(300 / portTICK_RATE_MS);

    return bme280_read_temperature(bme280, temperature);
}

esp_err_t read_humidity(float *humidity) {
    vTaskDelay(300 / portTICK_RATE_MS);

    return bme280_read_humidity(bme280, humidity);
}

esp_err_t read_pressure(float *pressure) {
    vTaskDelay(300 / portTICK_RATE_MS);

    return bme280_read_pressure(bme280, pressure);
}

void send_bme280_update_message(float temperature, float humidity, float pressure) {
    // TODO: hand the reading to the store once telemetry exists (M1).
    ESP_LOGI(
        BME_TAG,
        "BME280 reading. temp_c=%.2f rh_pct=%.1f pressure_hpa=%.1f",
        temperature,
        humidity,
        pressure
    );
}

void update_bme280_reading(void *taskParam) {
    bool last_read_failed = false;

    while (true) {
        float temperature = 0.0;
        float humidity = 0.0;
        float pressure = 0.0;

        esp_err_t err = read_temperature(&temperature);
        if (err == ESP_OK) {
            err = read_humidity(&humidity);
        }
        if (err == ESP_OK) {
            err = read_pressure(&pressure);
        }

        if (err != ESP_OK) {
            // skip this reading. never report made-up values.
            ESP_LOGE(
                BME_TAG, "Error (%s) reading BME280. Skipping reading.", esp_err_to_name(err)
            );
            last_read_failed = true;
        } else {
            if (last_read_failed) {
                ESP_LOGI(BME_TAG, "BME280 reads recovered.");
                last_read_failed = false;
            }

            send_bme280_update_message(temperature, humidity, pressure);
        }

        vTaskDelay(BME280_UPDATE_INTERVAL / portTICK_PERIOD_MS);
    }

    vTaskDelete(BME280TaskHandle);
}

void init_bme280() {
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
    };
    i2c_bus_handle_t i2c_bus = i2c_bus_create(I2C_MASTER_NUM, &conf);
    bme280 = bme280_create(i2c_bus, BME280_I2C_ADDRESS_DEFAULT);

    esp_err_t err = ESP_FAIL;
    if (bme280 != NULL) {
        err = bme280_default_init(bme280);
    }
    if (err != ESP_OK) {
        // no bme connected
        ESP_LOGE(
            BME_TAG,
            "Error (%s) initialising BME280 at 0x%02x. No readings until restart.",
            esp_err_to_name(err),
            BME280_I2C_ADDRESS_DEFAULT
        );
        return;
    }

    IS_BME_CONNECTED = 1;

    ESP_LOGI(BME_TAG, "BME280 initialised.");

    // wait for bme280 to start up
    vTaskDelay(300 / portTICK_PERIOD_MS);

    xTaskCreatePinnedToCore(
        update_bme280_reading, "BME280Task", 4096, NULL, 5, &BME280TaskHandle, 0
    );
}
