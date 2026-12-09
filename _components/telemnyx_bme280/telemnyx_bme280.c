#include <stdbool.h>
#include <string.h>

#include "bme280.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "i2c_bus.h"

#define I2C_MASTER_SDA_IO GPIO_NUM_6
#define I2C_MASTER_SCL_IO GPIO_NUM_7
#define I2C_MASTER_FREQ_HZ 100000
#define I2C_MASTER_NUM I2C_NUM_0

// forced mode, x1 oversampling, filter off: Bosch's "weather monitoring" settings
// (datasheet 3.5.1).
// one measurement takes 9.3 ms at most (datasheet 9.1); wait a little longer.
#define BME280_MEASURE_TIME 20 // ms
// bme280_default_init() leaves the sensor in normal mode at x16, where one conversion takes up to
// 112.8 ms. a mode change only takes effect when the running conversion ends (datasheet 3.3), so
// wait that out before the first forced measurement. (also: the driver's bme280_getctrl_meas()
// shifts osrs_p by 3, not 2, so pressure actually runs at x2. harmless; driver left as is.)
#define BME280_MODE_SWITCH_TIME 150 // ms

// TODO: measure the board's temperature offset. The C6 radio and regulator warm the BME280,
// so it reads high. Compare against a reference thermometer next to the sensor, after
// 30+ min warm-up, at room temp and in the fridge/freezer, with Wi-Fi reporting as normal.
// Then decide where the offset is applied (firmware vs backend) and correct RH with it.
// See docs/INVENTORY.md "Open TODOs".

const char *BME_TAG = "telemnyx_bme280";
bool IS_BME_CONNECTED = false;

bme280_handle_t bme280 = NULL;
i2c_bus_handle_t i2c_bus = NULL;

// set while reads are failing. SensorTask writes it, LEDTask reads it (LED5).
#define SENSOR_ERROR_BIT BIT0
static EventGroupHandle_t s_bme_event_group = NULL;

bool has_sensor_error() {
    return s_bme_event_group != NULL
        && (xEventGroupGetBits(s_bme_event_group) & SENSOR_ERROR_BIT) != 0;
}

// STYLE-DEVIATION: reads return esp_err_t instead of 0.0 on failure. In a cold room
// a failed read reported as 0.0 C looks like a real reading.
esp_err_t read_temperature(float *temperature) {
    return bme280_read_temperature(bme280, temperature);
}

esp_err_t read_humidity(float *humidity) {
    return bme280_read_humidity(bme280, humidity);
}

esp_err_t read_pressure(float *pressure) {
    return bme280_read_pressure(bme280, pressure);
}

// safe to call again after a failure: the I2C bus and sensor handle are created once.
esp_err_t init_bme280() {
    if (s_bme_event_group == NULL) {
        s_bme_event_group = xEventGroupCreate();
    }

    if (i2c_bus == NULL) {
        i2c_config_t conf = {
            .mode = I2C_MODE_MASTER,
            .sda_io_num = I2C_MASTER_SDA_IO,
            .sda_pullup_en = GPIO_PULLUP_ENABLE,
            .scl_io_num = I2C_MASTER_SCL_IO,
            .scl_pullup_en = GPIO_PULLUP_ENABLE,
            .master.clk_speed = I2C_MASTER_FREQ_HZ,
        };
        // i2c_bus first asks the new i2c_master driver for an existing bus, which logs an
        // error when there isn't one (there never is here). hide only that, then restore.
        esp_log_level_set("i2c.master", ESP_LOG_NONE);
        i2c_bus = i2c_bus_create(I2C_MASTER_NUM, &conf);
        esp_log_level_set("i2c.master", ESP_LOG_INFO);
    }
    if (i2c_bus != NULL && bme280 == NULL) {
        bme280 = bme280_create(i2c_bus, BME280_I2C_ADDRESS_DEFAULT);
    }

    esp_err_t err = ESP_FAIL;
    if (bme280 != NULL) {
        err = bme280_default_init(bme280);
    }
    if (err == ESP_OK) {
        err = bme280_set_sampling(
            bme280,
            BME280_MODE_FORCED,
            BME280_SAMPLING_X1,
            BME280_SAMPLING_X1,
            BME280_SAMPLING_X1,
            BME280_FILTER_OFF,
            BME280_STANDBY_MS_0_5
        );
    }

    if (err != ESP_OK) {
        // no bme connected. read_bme280() tries again next time.
        ESP_LOGE(
            BME_TAG,
            "Error (%s) initialising BME280 at 0x%02x. Will retry.",
            esp_err_to_name(err),
            BME280_I2C_ADDRESS_DEFAULT
        );
        IS_BME_CONNECTED = false;
        return err;
    }

    // let the last normal-mode conversion finish, so forced mode is really in effect.
    vTaskDelay(BME280_MODE_SWITCH_TIME / portTICK_PERIOD_MS);

    IS_BME_CONNECTED = true;
    ESP_LOGI(BME_TAG, "BME280 initialised. mode=forced oversampling=x1 filter=off");

    return ESP_OK;
}

// one forced measurement: the sensor measures once, then sleeps (less self-heating).
esp_err_t read_bme280(float *temperature, float *humidity, float *pressure) {
    if (!IS_BME_CONNECTED) {
        esp_err_t err = init_bme280();
        if (err != ESP_OK) {
            xEventGroupSetBits(s_bme_event_group, SENSOR_ERROR_BIT);
            return err;
        }
    }

    // writing forced mode starts one measurement. a fixed wait, not the driver's
    // bme280_take_forced_measurement(): that polls the busy bit without checking I2C errors,
    // so a sensor unplugged mid-measurement could hang this task forever.
    esp_err_t err = bme280_set_sampling(
        bme280,
        BME280_MODE_FORCED,
        BME280_SAMPLING_X1,
        BME280_SAMPLING_X1,
        BME280_SAMPLING_X1,
        BME280_FILTER_OFF,
        BME280_STANDBY_MS_0_5
    );
    if (err == ESP_OK) {
        vTaskDelay(BME280_MEASURE_TIME / portTICK_PERIOD_MS);
        err = read_temperature(temperature);
    }
    if (err == ESP_OK) {
        err = read_humidity(humidity);
    }
    if (err == ESP_OK) {
        err = read_pressure(pressure);
    }

    if (err != ESP_OK) {
        // re-initialise next time, in case the sensor was reset or replugged.
        IS_BME_CONNECTED = false;
        xEventGroupSetBits(s_bme_event_group, SENSOR_ERROR_BIT);
    } else {
        xEventGroupClearBits(s_bme_event_group, SENSOR_ERROR_BIT);
    }

    return err;
}
