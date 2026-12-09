#include <inttypes.h>
#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "nvs_flash.h"
#include "sntp_recv.h"
#include "store.h"
#include "string.h"
#include "telemnyx_bme280.h"
#include "telemnyx_nvs.h"
#include "telemnyx_pir.h"
#include "telemnyx_reset.h"
#include "telemetry.h"
#include "uplink.h"
#include "wifi_sta.h"

static const char *TAG = "telemnyx";

#define STORE_MOUNT_PATH "/lfs"
#define STORE_PARTITION "littlefs"

static device_identity_t identity;
static seq_state_t seq_state;
static uint32_t boot_id = 0;

// reads what gen_nvs.py provisioned. returns false if anything is missing or invalid.
// never logs the secret.
static bool load_identity() {
    bool ok = true;

    if (read_string_from_nvs("device_id", identity.device_id, sizeof(identity.device_id)) != ESP_OK
        || !is_valid_device_id(identity.device_id)) {
        ESP_LOGE(TAG, "device_id missing or invalid in NVS.");
        ok = false;
    }

    if (read_string_from_nvs("key_id", identity.key_id, sizeof(identity.key_id)) != ESP_OK
        || !is_valid_key_id(identity.key_id)) {
        ESP_LOGE(TAG, "key_id missing or invalid in NVS.");
        ok = false;
    }

    size_t secret_len = 0;
    if (read_blob_from_nvs("secret", identity.secret, sizeof(identity.secret), &secret_len)
            != ESP_OK
        || secret_len != TELEMETRY_SECRET_LEN) {
        ESP_LOGE(TAG, "secret missing or not %d bytes in NVS.", TELEMETRY_SECRET_LEN);
        ok = false;
    }

    if (read_string_from_nvs("ingest_url", identity.ingest_url, sizeof(identity.ingest_url))
            != ESP_OK
        || strncmp(identity.ingest_url, "https://", 8) != 0) {
        ESP_LOGE(TAG, "ingest_url missing or not https:// in NVS.");
        ok = false;
    }

    return ok;
}

// boot_id goes up by one every boot. seq resumes at the saved ceiling (handoff 5.3).
static void count_boot() {
    uint32_t saved_boot_id = 0; // missing on the very first boot
    read_u32_from_state("boot_id", &saved_boot_id);
    boot_id = saved_boot_id + 1;
    if (write_u32_to_state("boot_id", boot_id) != ESP_OK) {
        ESP_LOGE(TAG, "Could not save boot_id. The next boot may reuse it.");
    }

    uint32_t saved_ceil = 0;
    read_u32_from_state("seq_ceil", &saved_ceil);
    seq_boot(&seq_state, saved_ceil);
    if (write_u32_to_state("seq_ceil", seq_state.seq_ceil) != ESP_OK) {
        ESP_LOGE(TAG, "Could not save seq_ceil. seq may repeat after the next reboot.");
    }

    ESP_LOGI(
        TAG,
        "Boot counted. boot_id=%" PRIu32 " seq=%" PRIu32 " seq_ceil=%" PRIu32,
        boot_id,
        seq_state.seq,
        seq_state.seq_ceil
    );
}

// Main application
void app_main() {
    // Initialize NVS
    telemnyx_nvs_init();
    set_up_reset();

    char ssid[33] = {0}; // 32 + NUL, per 802.11
    char password[65] = {0}; // 64 + NUL, per WPA2

    // a missing password means an open network.
    read_string_from_nvs("wifi_pass", password, sizeof(password));

    bool has_wifi = read_string_from_nvs("wifi_ssid", ssid, sizeof(ssid)) == ESP_OK;
    bool has_identity = load_identity();

    if (!has_wifi || !has_identity) {
        // not provisioned. can't start up.
        // credentials and keys come from flashing nvs.bin (see README).
        ESP_LOGE(TAG, "Device not provisioned. Run firmware/tools/gen_nvs.py --port <port>.");
        set_led_red();

        while (true) {
            vTaskDelay(10000 / portTICK_PERIOD_MS);
        }
    }

    count_boot();

    // the reading queue. if it can't be opened, readings can't be kept through outages,
    // but the device still runs.
    if (store_mount(STORE_MOUNT_PATH, STORE_PARTITION) != ESP_OK
        || store_init(STORE_MOUNT_PATH) != 0) {
        ESP_LOGE(TAG, "Reading queue unavailable. Readings will be lost while offline.");
    } else {
        ESP_LOGI(TAG, "Reading queue opened. queue_depth=%" PRIu32, store_count());
    }

    ESP_LOGI(
        TAG,
        "Device identity loaded. device_id=%s key_id=%s ingest_url=%s",
        identity.device_id,
        identity.key_id,
        identity.ingest_url
    );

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
