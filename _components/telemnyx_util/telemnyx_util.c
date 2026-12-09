#include "telemnyx_util.h"
#include <esp_ota_ops.h>
#include "esp_log.h"
#include "esp_mac.h"
#include <sys/time.h>

const char* UTIL_TAG = "telemnyx_util";

uint8_t* get_mac() {
    static uint8_t base_mac_addr[6] = {0};
    esp_read_mac(base_mac_addr, ESP_MAC_EFUSE_FACTORY);
    return base_mac_addr;
}

const char *get_app_version() {
    const esp_app_desc_t *desc = esp_app_get_description();
    return desc->version;
}

int64_t xx_time_get_time() {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (tv.tv_sec * 1000000L + tv.tv_usec);
}
