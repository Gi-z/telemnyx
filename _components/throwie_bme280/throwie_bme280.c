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

const char *BME_TAG = "throwie_bme280";
bool IS_BME_CONNECTED = false;

bme280_handle_t bme280 = NULL;
TaskHandle_t BME280TaskHandle = NULL;

float read_temperature() {
    vTaskDelay(300 / portTICK_RATE_MS);

    float temperature = 0.0;
    bme280_read_temperature(bme280, &temperature);
    return temperature;
}

float read_humidity() {
    vTaskDelay(300 / portTICK_RATE_MS);

    float humidity = 0.0;
    bme280_read_humidity(bme280, &humidity);
    return humidity;
}

float read_pressure() {
    vTaskDelay(300 / portTICK_RATE_MS);

    float pressure = 0.0;
    bme280_read_pressure(bme280, &pressure);
    return pressure;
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
    while (true) {
        float temperature = read_temperature();
        float humidity = read_humidity();
        float pressure = read_pressure();

        send_bme280_update_message(temperature, humidity, pressure);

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

    int result = bme280_default_init(bme280);
    if (result != 0) {
        // no bme connected
        return;
    }

    IS_BME_CONNECTED = 1;

    ESP_LOGI("BME280:", "bme280_default_init:%d", bme280_default_init(bme280));

    // wait for bme280 to start up
    vTaskDelay(300 / portTICK_PERIOD_MS);

    xTaskCreatePinnedToCore(
        update_bme280_reading, "BME280Task", 4096, NULL, 5, &BME280TaskHandle, 0
    );
}
