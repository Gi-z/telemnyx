#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs_flash.h"
#include "sntp_recv.h"
#include "string.h"
#include "telemnyx_bme280.h"
#include "telemnyx_nvs.h"
#include "telemnyx_pir.h"
#include "telemnyx_reset.h"
#include "uplink.h"
#include "wifi_sta.h"

static const char *TAG = "telemnyx";

// Main application
void app_main() {
    // Initialize NVS
    telemnyx_nvs_init();
    set_up_reset();

    char ssid[33] = {0}; // 32 + NUL, per 802.11
    char password[65] = {0}; // 64 + NUL, per WPA2

    // a missing password means an open network.
    read_string_from_nvs("wifi_pass", password, sizeof(password));

    if (read_string_from_nvs("wifi_ssid", ssid, sizeof(ssid)) != ESP_OK) {
        // no stored credentials. can't start up.
        // credentials are provisioned by flashing nvs.bin (see README).
        ESP_LOGE(TAG, "No Wi-Fi credentials in NVS. Run firmware/tools/gen_nvs.py --port <port>.");
        set_led_red();

        while (true) {
            vTaskDelay(10000 / portTICK_PERIOD_MS);
        }
    }

    play_startup_pattern();

    wifi_init_sta("telemnyx", ssid, password);

    // init sntp
    init_time();

    // M0: prove the data path. public IP/org shows traffic leaves via Telnyx.
    log_public_ip();
    post_echo_test();

    ESP_LOGI(
        TAG,
        "Main task stack after TLS. min_free_bytes=%u",
        (unsigned) uxTaskGetStackHighWaterMark(NULL)
    );

    // Disable RGB LED on C6 devboard.
    gpio_set_level(8, 0);

    ESP_LOGI(TAG, "Ready to receive!");

    // flash rgb to indicate ready.
    stop_startup_pattern();
    cycle_rgb();

    init_bme280();
    set_up_pir();

    while (true) {
        vTaskDelay(1000);
    }
}
