#include <inttypes.h>
#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "sntp_recv.h"
#include "store.h"
#include "string.h"
#include <sys/time.h>
#include "telemnyx_bme280.h"
#include "telemnyx_nvs.h"
#include "telemnyx_pir.h"
#include "telemnyx_reset.h"
#include "runtime_cfg.h"
#include "telemetry.h"
#include "uplink.h"
#include "wifi_sta.h"

static const char *TAG = "telemnyx";

#define STORE_MOUNT_PATH "/lfs"
#define STORE_PARTITION "littlefs"

#define CFG_CHECK_TIME 5000 // ms. longest wait before noticing a new (shorter) interval

TaskHandle_t SensorTaskHandle = NULL;
static bool reset_reason_sent = false;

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

// esp_reset_reason() as the name sent in the first reading after boot. [a-z_]{1,15}.
static const char *reset_reason_name(esp_reset_reason_t reason) {
    switch (reason) {
    case ESP_RST_POWERON:
        return "power_on";
    case ESP_RST_EXT:
        return "external";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "int_watchdog";
    case ESP_RST_TASK_WDT:
        return "task_watchdog";
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep_sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    case ESP_RST_USB:
        return "usb";
    case ESP_RST_JTAG:
        return "jtag";
    case ESP_RST_EFUSE:
        return "efuse";
    case ESP_RST_PWR_GLITCH:
        return "power_glitch";
    case ESP_RST_CPU_LOCKUP:
        return "cpu_lockup";
    default:
        return "unknown";
    }
}

// the host part of ingest_url, for logs: "https://host/path" -> "host".
static void ingest_host(char *host, size_t len) {
    const char *start = strstr(identity.ingest_url, "://");
    start = start != NULL ? start + 3 : identity.ingest_url;
    size_t n = strcspn(start, "/:?");
    if (n >= len) {
        n = len - 1;
    }
    memcpy(host, start, n);
    host[n] = 0;
}

// the boot banner (handoff 5.10). never logs secrets.
static void log_boot_banner() {
    const esp_app_desc_t *app = esp_app_get_description();
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    char host[64];
    ingest_host(host, sizeof(host));

    ESP_LOGI(
        TAG,
        "Boot. fw=%s idf=%s chip=%s rev=v%d.%d boot_id=%" PRIu32 " reset_reason=%s seq=%" PRIu32,
        app->version,
        app->idf_ver,
        CONFIG_IDF_TARGET,
        chip.revision / 100,
        chip.revision % 100,
        boot_id,
        reset_reason_name(esp_reset_reason()),
        seq_state.seq
    );
    ESP_LOGI(
        TAG,
        "Config. device_id=%s key_id=%s ingest_host=%s cfg_ver=%" PRIu32 " interval_s=%" PRIu32
        " conn_mode=%" PRIu32 " dev_accept_any_2xx=%s",
        identity.device_id,
        identity.key_id,
        host,
        get_cfg_ver(),
        get_interval_s(),
        get_conn_mode(),
#if CONFIG_UPLINK_DEV_ACCEPT_ANY_2XX
        "y"
#else
        "n"
#endif
    );
}

// reads the sensor, builds one reading and queues it. a failed sensor read is skipped: no seq is
// used and the motion count waits for the next reading.
static void take_reading(const char *trigger) {
    float temperature = 0.0;
    float humidity = 0.0;
    float pressure = 0.0;

    esp_err_t err = read_bme280(&temperature, &humidity, &pressure);
    if (err != ESP_OK) {
        // read_bme280() has set the sensor error, so LEDTask shows LED5 solid.
        ESP_LOGE(
            TAG,
            "Error (%s) reading BME280. Skipping reading. trigger=%s",
            esp_err_to_name(err),
            trigger
        );
        return;
    }

    reading_t reading = {0};
    bool save_ceil = false;

    reading.boot_id = boot_id;
    reading.seq = seq_take(&seq_state, &save_ceil);
    if (save_ceil) {
        // the next block of seq numbers must be saved before this one is stored.
        if (write_u32_to_state("seq_ceil", seq_state.seq_ceil) != ESP_OK) {
            ESP_LOGE(TAG, "Could not save seq_ceil. seq may repeat after the next reboot.");
        }
    }

    // never a made-up timestamp: 0 until SNTP has synced (handoff 5.4).
    reading.ts_synced = is_time_synced();
    if (reading.ts_synced) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        reading.ts_ms = (int64_t) tv.tv_sec * 1000 + tv.tv_usec / 1000;
    }

    reading.uptime_ms = esp_timer_get_time() / 1000;
    reading.temp_c = temperature;
    reading.rh_pct = humidity;
    reading.pressure_hpa = pressure;
    reading.motion_count = take_motion_count();
    reading.wifi_rssi_dbm = get_wifi_rssi();
    reading.queue_depth = store_count();
    reading.dropped = store_dropped();
    reading.cfg_ver = get_cfg_ver(); // tells the server which config this device is running

    if (!reset_reason_sent) {
        strncpy(
            reading.reset_reason,
            reset_reason_name(esp_reset_reason()),
            sizeof(reading.reset_reason) - 1
        );
    }

    if (store_push(&reading) != 0) {
        ESP_LOGE(TAG, "Could not store reading. Reading lost. seq=%" PRIu32, reading.seq);
        return;
    }
    reset_reason_sent = true;
    notify_reading_stored();

    if (store_dropped() > reading.dropped) {
        ESP_LOGW(
            TAG,
            "Queue full. Oldest reading dropped. dropped_since_boot=%" PRIu32,
            store_dropped()
        );
    }

    ESP_LOGI(
        TAG,
        "Reading stored. seq=%" PRIu32 " trigger=%s ts_synced=%s temp_c=%.2f rh_pct=%.1f"
        " pressure_hpa=%.1f motion_count=%" PRIu32 " queue_depth=%" PRIu32,
        reading.seq,
        trigger,
        reading.ts_synced ? "true" : "false",
        reading.temp_c,
        reading.rh_pct,
        reading.pressure_hpa,
        reading.motion_count,
        reading.queue_depth
    );
}

// a reading every interval_s, plus one right away when the PIR asks for it.
// motion readings don't move the interval schedule.
void take_readings(void *params) {
    int64_t last_due = 0; // us since boot. when the last interval reading was due
    bool first = true;

    while (true) {
        int64_t now = esp_timer_get_time();

        // read every pass: the server can change the interval at any time (handoff 5.7). the next
        // reading is then due one new interval after the last one.
        int64_t interval_us = (int64_t) get_interval_s() * 1000000;
        int64_t next_due = first ? now : last_due + interval_us;

        if (now >= next_due) {
            take_reading("interval");

            // stay on schedule, unless it fell behind (e.g. a long sensor retry or a shorter
            // interval): then restart from now rather than catching up in a burst.
            last_due = (now - next_due < interval_us) ? next_due : now;
            first = false;
            continue;
        }

        uint32_t wait_ms = (next_due - now) / 1000 + 1;
        if (wait_ms > CFG_CHECK_TIME) {
            wait_ms = CFG_CHECK_TIME;
        }
        if (wait_for_motion_reading(wait_ms)) {
            take_reading("motion");
        }
    }

    vTaskDelete(NULL);
}

#define HEALTH_INTERVAL 600 // s between health lines

// minimum free stack of a task since it started, in bytes. -1 if there's no such task.
// task names are at most configMAX_TASK_NAME_LEN - 1 (15) chars; xTaskGetHandle asserts on longer.
static int stack_free(const char *task_name) {
    if (strlen(task_name) >= configMAX_TASK_NAME_LEN) {
        return -1;
    }
    TaskHandle_t task = xTaskGetHandle(task_name);
    if (task == NULL) {
        return -1;
    }
    return (int) uxTaskGetStackHighWaterMark(task);
}

// heap and the closest each task has come to running out of stack. for the soak.
static void log_health() {
    ESP_LOGI(
        TAG,
        "Health. uptime_s=%" PRId64 " heap_free=%" PRIu32 " heap_min=%" PRIu32
        " stack_min_free: main=%d sensor=%d uplink=%d led=%d pir=%d wifi=%d reset=%d",
        esp_timer_get_time() / 1000000,
        esp_get_free_heap_size(),
        esp_get_minimum_free_heap_size(),
        stack_free("main"),
        stack_free("SensorTask"),
        stack_free("UplinkTask"),
        stack_free("LEDTask"),
        stack_free("PIRTask"),
        stack_free("WiFiRetryTask"),
        stack_free("ResetTask")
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
    load_runtime_cfg();

    // the reading queue. if it can't be opened, readings can't be kept through outages,
    // but the device still runs.
    if (store_mount(STORE_MOUNT_PATH, STORE_PARTITION) != ESP_OK
        || store_init(STORE_MOUNT_PATH) != 0) {
        ESP_LOGE(TAG, "Reading queue unavailable. Readings will be lost while offline.");
    } else {
        ESP_LOGI(TAG, "Reading queue opened. queue_depth=%" PRIu32, store_count());
    }

    log_boot_banner();

    // sensors start before Wi-Fi, so readings are queued even if the hotspot isn't there yet.
    init_bme280(); // a failure is logged and retried on each reading
    set_up_pir();
    // 8 KB: store_push() goes through the VFS into LittleFS, which recurses deeply when it
    // compacts metadata, and the reading log formats floats. 4 KB likely crashed the first soak.
    xTaskCreatePinnedToCore(take_readings, "SensorTask", 8192, NULL, 5, &SensorTaskHandle, 0);

    play_startup_pattern();

    wifi_init_sta("telemnyx", ssid, password);

    // init sntp
    init_time();

    // proof of the data path: the public IP's network should be Telnyx (handoff 5.8).
    // TODO: skip in benchmark runs (it costs bytes).
    log_public_ip();

    start_uplink(&identity);

    // // Disable RGB LED on C6 devboard.
    // gpio_set_level(8, 0);

    ESP_LOGI(TAG, "Ready to receive!");

    // flash rgb to indicate ready.
    stop_startup_pattern();
    cycle_rgb();
    start_led_status();

    log_health();

    while (true) {
        vTaskDelay((HEALTH_INTERVAL * 1000) / portTICK_PERIOD_MS);
        log_health();
    }
}
