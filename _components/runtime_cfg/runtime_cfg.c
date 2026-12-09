#include "runtime_cfg.h"

#include <inttypes.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "telemetry.h"
#include "telemnyx_nvs.h"

const char *CFG_TAG = "runtime_cfg";

// UplinkTask writes these; SensorTask and UplinkTask read them.
static SemaphoreHandle_t cfg_mutex = NULL;
static uint32_t cfg_ver = 0;
static uint32_t interval_s = DEFAULT_INTERVAL_S;
static uint32_t conn_mode = CONFIG_UPLINK_CONN_MODE;

static bool is_valid_cfg(uint32_t ver, uint32_t new_interval_s, uint32_t new_conn_mode) {
    return ver > 0 && new_interval_s >= CFG_INTERVAL_MIN && new_interval_s <= CFG_INTERVAL_MAX
        && new_conn_mode <= CFG_CONN_MODE_SUPPORTED;
}

void load_runtime_cfg() {
    if (cfg_mutex == NULL) {
        cfg_mutex = xSemaphoreCreateMutex();
    }

    uint32_t saved_ver = 0;
    uint32_t saved_interval_s = 0;
    uint32_t saved_conn_mode = 0;

    // missing on a device the server has never configured: keep the defaults.
    bool saved = read_u32_from_state("cfg_ver", &saved_ver) == ESP_OK
              && read_u32_from_state("interval_s", &saved_interval_s) == ESP_OK
              && read_u32_from_state("conn_mode", &saved_conn_mode) == ESP_OK
              && is_valid_cfg(saved_ver, saved_interval_s, saved_conn_mode);

    if (saved) {
        cfg_ver = saved_ver;
        interval_s = saved_interval_s;
        conn_mode = saved_conn_mode;
    }

    ESP_LOGI(
        CFG_TAG,
        "Runtime config loaded. source=%s cfg_ver=%" PRIu32 " interval_s=%" PRIu32
        " conn_mode=%" PRIu32,
        saved ? "nvs" : "defaults",
        cfg_ver,
        interval_s,
        conn_mode
    );
}

bool apply_runtime_cfg(uint32_t ver, uint32_t new_interval_s, uint32_t new_conn_mode) {
    if (!is_valid_cfg(ver, new_interval_s, new_conn_mode)) {
        // not acked: readings keep the old cfg_ver, so the server can see it wasn't taken.
        ESP_LOGW(
            CFG_TAG,
            "Config not applied: out of range or not supported. ver=%" PRIu32
            " interval_s=%" PRIu32 " conn_mode=%" PRIu32,
            ver,
            new_interval_s,
            new_conn_mode
        );
        return false;
    }

    xSemaphoreTake(cfg_mutex, portMAX_DELAY);
    uint32_t old_ver = cfg_ver;
    cfg_ver = ver;
    interval_s = new_interval_s;
    conn_mode = new_conn_mode;
    xSemaphoreGive(cfg_mutex);

    // saved after it's applied: if a write fails, the next boot reports the old cfg_ver and the
    // server sends the config again.
    esp_err_t err = write_u32_to_state("interval_s", new_interval_s);
    if (err == ESP_OK) {
        err = write_u32_to_state("conn_mode", new_conn_mode);
    }
    if (err == ESP_OK) {
        // cfg_ver last, so a partly saved config is never marked as current.
        err = write_u32_to_state("cfg_ver", ver);
    }
    if (err != ESP_OK) {
        ESP_LOGE(CFG_TAG, "Could not save config. Applied until the next reboot only.");
    }

    ESP_LOGI(
        CFG_TAG,
        "Config applied. cfg_ver=%" PRIu32 "->%" PRIu32 " interval_s=%" PRIu32
        " conn_mode=%" PRIu32,
        old_ver,
        ver,
        new_interval_s,
        new_conn_mode
    );
    return true;
}

uint32_t get_cfg_ver() {
    xSemaphoreTake(cfg_mutex, portMAX_DELAY);
    uint32_t value = cfg_ver;
    xSemaphoreGive(cfg_mutex);
    return value;
}

uint32_t get_interval_s() {
    xSemaphoreTake(cfg_mutex, portMAX_DELAY);
    uint32_t value = interval_s;
    xSemaphoreGive(cfg_mutex);
    return value;
}

uint32_t get_conn_mode() {
    xSemaphoreTake(cfg_mutex, portMAX_DELAY);
    uint32_t value = conn_mode;
    xSemaphoreGive(cfg_mutex);
    return value;
}
