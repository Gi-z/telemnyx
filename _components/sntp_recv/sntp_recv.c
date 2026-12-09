#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_sntp.h"
#include "esp_netif_sntp.h"
#include "sntp_recv.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <stdbool.h>

#define TIME_SYNCED_BIT BIT0

TaskHandle_t SNTPTaskHandle = NULL;

// set once the clock has been synced. read by SensorTask (ts_synced).
static EventGroupHandle_t s_time_event_group = NULL;

// where the clock was put at the last sync, to log how far the next sync moves it.
static int64_t last_sync_time = 0; // us since epoch
static int64_t last_sync_uptime = 0; // us since boot

static void obtain_time(void);
static void initialize_sntp(void);

void time_sync_notification_cb(struct timeval *tv)
{
    int64_t uptime = esp_timer_get_time();
    int64_t synced_time = (int64_t) tv->tv_sec * 1000000 + tv->tv_usec;

    if (!is_time_synced()) {
        ESP_LOGI(
            "sntp_recv", "Time synced. first_sync=y unix_s=%" PRId64, synced_time / 1000000
        );
    } else {
        // where the clock would have been without this sync.
        int64_t expected_time = last_sync_time + (uptime - last_sync_uptime);
        ESP_LOGI(
            "sntp_recv",
            "Time synced. first_sync=n moved_ms=%" PRId64,
            (synced_time - expected_time) / 1000
        );
    }

    last_sync_time = synced_time;
    last_sync_uptime = uptime;
    xEventGroupSetBits(s_time_event_group, TIME_SYNCED_BIT);
}

bool is_time_synced()
{
    if (s_time_event_group == NULL) {
        return false;
    }
    return (xEventGroupGetBits(s_time_event_group) & TIME_SYNCED_BIT) != 0;
}

static void initialize_sntp(void)
{
    ESP_LOGI("sntp_recv", "Initializing SNTP");
    if (s_time_event_group == NULL) {
        s_time_event_group = xEventGroupCreate();
    }
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(time_sync_notification_cb);
    esp_sntp_init();
}

static void obtain_time(void)
{
    // initialize_sntp();
    sntp_restart();
    // wait for time to be set
    time_t now = 0;
    struct tm timeinfo = { 0 };
    int retry = 0;
    const int retry_count = 10;
    while (sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET && ++retry < retry_count) {
        ESP_LOGI("sntp_recv", "Waiting for system time to be set... (%d/%d)", retry, retry_count);
        vTaskDelay(2000 / portTICK_PERIOD_MS);
    }
    time(&now);
    localtime_r(&now, &timeinfo);

    // esp_netif_sntp_deinit();
}

void obtain_time_loop() {
    while (true) {
        // vTaskDelay((1000 * 300) / portTICK_PERIOD_MS);
        vTaskDelay((1000 * 1800) / portTICK_PERIOD_MS);
        obtain_time();
    }
}

void reset_rtc_time() {
    struct timeval tv = {.tv_sec = 0, .tv_usec = 0};
    settimeofday(&tv, NULL);
}

void init_time() {
    // reset time on every reboot.
    // persisted time may be drifted.
    reset_rtc_time();

    // time stuff
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);
    // Is time set? If not, tm_year will be (1970 - 1900).
    if (timeinfo.tm_year < (2016 - 1900)) {
        ESP_LOGI("sntp_recv", "Time is not set yet. Connecting to WiFi and getting time over NTP.");
        // ESP_ERROR_CHECK( esp_event_loop_create_default() );
        initialize_sntp();
        obtain_time();
        // update 'now' variable with current time
        time(&now);
    }

    char strftime_buf[64];

    // Set timezone to Eastern Standard Time and print local time
    setenv("TZ", "GMT0", 1);
    tzset();
    localtime_r(&now, &timeinfo);
    strftime(strftime_buf, sizeof(strftime_buf), "%c", &timeinfo);
    ESP_LOGI("sntp_recv", "The current date/time in London is: %s", strftime_buf);

    // xTaskCreatePinnedToCore(obtain_time_loop, "SNTPTask", 4096, NULL, 5, &SNTPTaskHandle, 1);
}
