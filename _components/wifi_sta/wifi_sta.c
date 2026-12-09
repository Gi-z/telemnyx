#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/netdb.h"

#define WIFI_RECONNECT_MIN_DELAY 1000 // 1 s in ms
#define WIFI_RECONNECT_MAX_DELAY 10000 // 10 s in ms. a retry is a local scan: no cellular bytes

const char *WIFI_TAG = "wifi_sta";

/* FreeRTOS event group to signal when we are connected*/
static EventGroupHandle_t s_wifi_event_group;

static esp_event_handler_instance_t instance_any_id;
static esp_event_handler_instance_t instance_got_ip;

TaskHandle_t WiFiRetryTaskHandle = NULL;

/* The event group bits:
 * - we are connected to the AP with an IP
 * - we were disconnected and the reconnect task should retry
 * - we got an IP since the last retry, so the backoff starts over */
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_RETRY_BIT BIT1
#define WIFI_BACKOFF_RESET_BIT BIT2

// STYLE-DEVIATION: reconnect with backoff instead of esp_restart() on disconnect.
// A reboot on every hotspot drop would lose queued readings and bump boot_id (gate 3, 5).
static void event_handler(
    void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data
) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(WIFI_TAG, "Associated with access point.");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *event = (wifi_event_sta_disconnected_t *) event_data;
        ESP_LOGW(
            WIFI_TAG,
            "Disconnected from access point. reason=%d rssi=%d",
            event->reason,
            event->rssi
        );

        // don't block the event loop. the reconnect task does the waiting.
        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_RETRY_BIT);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *) event_data;
        ESP_LOGI(WIFI_TAG, "Got IP. ip=" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_BACKOFF_RESET_BIT);
    }
}

void reconnect_wifi(void *params) {
    int attempt = 0;
    int delay_ms = WIFI_RECONNECT_MIN_DELAY;

    while (true) {
        // wait until the event handler asks for a retry.
        xEventGroupWaitBits(s_wifi_event_group, WIFI_RETRY_BIT, pdTRUE, pdFALSE, portMAX_DELAY);

        // a connection since the last retry resets the backoff.
        EventBits_t bits = xEventGroupClearBits(s_wifi_event_group, WIFI_BACKOFF_RESET_BIT);
        if (bits & WIFI_BACKOFF_RESET_BIT) {
            attempt = 0;
            delay_ms = WIFI_RECONNECT_MIN_DELAY;
        }

        attempt++;
        ESP_LOGI(WIFI_TAG, "Reconnecting to Wi-Fi. attempt=%d backoff_ms=%d", attempt, delay_ms);
        vTaskDelay(delay_ms / portTICK_PERIOD_MS);

        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGE(WIFI_TAG, "Error (%s) calling esp_wifi_connect.", esp_err_to_name(err));
            xEventGroupSetBits(s_wifi_event_group, WIFI_RETRY_BIT);
        }

        delay_ms = delay_ms * 2;
        if (delay_ms > WIFI_RECONNECT_MAX_DELAY) {
            delay_ms = WIFI_RECONNECT_MAX_DELAY;
        }
    }

    vTaskDelete(NULL);
}

void wait_for_connection() {
    /* Waiting until the connection is established (WIFI_CONNECTED_BIT).
     * Retries are handled by reconnect_wifi(), so this waits forever. */
    xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE, portMAX_DELAY);

    ESP_LOGI(WIFI_TAG, "Connected to access point.");

    // handlers stay registered so later disconnects are handled.
}

int is_wifi_connected() {
    if (s_wifi_event_group == NULL) {
        return 0;
    }
    return (xEventGroupGetBits(s_wifi_event_group) & WIFI_CONNECTED_BIT) != 0;
}

// RSSI of the access point, or -127 when not connected (the schema's lowest value).
int get_wifi_rssi() {
    wifi_ap_record_t ap_info;
    if (!is_wifi_connected() || esp_wifi_sta_get_ap_info(&ap_info) != ESP_OK) {
        return -127;
    }
    return ap_info.rssi;
}

void wifi_init_sta(const char *TAG, const char *ssid, const char *password) {
    s_wifi_event_group = xEventGroupCreate();

    ESP_LOGI(TAG, "Attempting to connect to SSID: \"%s\"", ssid);

    wifi_config_t wifi_config = {0};

    strncpy((char *) wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char *) wifi_config.sta.password, password, sizeof(wifi_config.sta.password));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id
                        ));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip
                        ));

    xTaskCreatePinnedToCore(
        reconnect_wifi, "WiFiRetryTask", 3072, NULL, 5, &WiFiRetryTaskHandle, 0
    );

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(WIFI_TAG, "wifi_init_sta finished.");

    wait_for_connection();
}
