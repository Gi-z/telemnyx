#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "mdns.h"

#include "throwie_ota.h"
#include "throwie_nvs.h"

uint8_t CONFIG_CSI_SEND_MAC[] = {0x00, 0x16, 0xea, 0x12, 0x34, 0x56};
uint8_t base_mac_addr[6] = {0};

/* FreeRTOS event group to signal when we are connected*/
static EventGroupHandle_t s_wifi_event_group;

static esp_event_handler_instance_t instance_any_id;
static esp_event_handler_instance_t instance_got_ip;

/* The event group allows multiple bits for each event, but we only care about
 * two events:
 * - we are connected to the AP with an IP
 * - we failed to connect after the maximum amount of retries */
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

static void event_handler(
    void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data
) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGI("wifi_sta", "received WIFI_EVENT_STA_DISCONNECTED. rebooting.");
        esp_restart(); // Easier than restarting both sockets.
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *) event_data;
        ESP_LOGI("wifi_sta", "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

void wait_for_connection() {
    /* Waiting until either the connection is established (WIFI_CONNECTED_BIT) or
     * connection failed for the maximum number of re-tries (WIFI_FAIL_BIT). The
     * bits are set by event_handler() (see above) */
    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY
    );

    /* xEventGroupWaitBits() returns the bits before the call returned, hence we
     * can test which event actually happened. */
    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(
            "wifi_sta",
            "connected to ap SSID:%s password:%s",
            //  EXAMPLE_ESP_WIFI_SSID, EXAMPLE_ESP_WIFI_PASS);
            "csi-monitor",
            ""
        );
    } else if (bits & WIFI_FAIL_BIT) {
        ESP_LOGI(
            "wifi_sta",
            "Failed to connect to SSID:%s, password:%s",
            //  EXAMPLE_ESP_WIFI_SSID, EXAMPLE_ESP_WIFI_PASS);
            "csi-monitor",
            ""
        );
    } else {
        ESP_LOGE("wifi_sta", "UNEXPECTED EVENT");
    }

    /* The event will not be processed after unregister */
    ESP_ERROR_CHECK(
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, instance_got_ip)
    );
    ESP_ERROR_CHECK(
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, instance_any_id)
    );
    vEventGroupDelete(s_wifi_event_group);
}

const char *get_instance(const char *TAG) {
    esp_read_mac(base_mac_addr, ESP_MAC_EFUSE_FACTORY);
    static char mac_str[19]; // Buffer to hold the formatted MAC address
    sprintf(
        mac_str,
        "%s %02X%02X%02X%02X%02X%02X",
        TAG,
        base_mac_addr[0],
        base_mac_addr[1],
        base_mac_addr[2],
        base_mac_addr[3],
        base_mac_addr[4],
        base_mac_addr[5]
    );
    return mac_str;
}

void mdns_advertise(const char *TAG) {
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == NULL) {
        netif = esp_netif_create_default_wifi_sta(); // fallback if not created
    }

    // initialize mDNS service
    esp_err_t err = mdns_init();
    if (err) {
        printf("MDNS Init failed: %d\n", err);
        return;
    }

    // TODO: refactor the hostname crap.
    // Last time I split it out into a separate function,
    // it would truncate and only use the last 3 chars.
    esp_read_mac(base_mac_addr, ESP_MAC_EFUSE_FACTORY);
    char hostname[24]; // Buffer to hold the formatted MAC address

    sprintf(
        hostname,
        "%s-%02X%02X%02X%02X%02X%02X",
        TAG,
        base_mac_addr[0],
        base_mac_addr[1],
        base_mac_addr[2],
        base_mac_addr[3],
        base_mac_addr[4],
        base_mac_addr[5]
    );

    // generate hostname
    ESP_LOGI("hostname", "%s.local", hostname);

    ESP_ERROR_CHECK(esp_netif_set_hostname(netif, hostname));

    const char *instance = get_instance(TAG);

    // set hostname
    mdns_hostname_set(hostname);
    // set default instance
    mdns_instance_name_set(instance);

    // generate _TXT records.
    const char *version = get_current_app_version();
    const char *location = read_string_from_nvs("location");

    int txt_records = 2;
    mdns_txt_item_t serviceTxtData[2] = {
        {"version",  version},
        {"location", location}
    };

    mdns_service_add(NULL, "_throwiedata", "_udp", 6969, NULL, 0);
    mdns_service_txt_set("_throwiedata", "_udp", serviceTxtData, txt_records);

    if (strcmp(TAG, "injector") == 0) {
        mdns_service_add(NULL, "_throwieinjector", "_tcp", 6971, NULL, 0);
        mdns_service_txt_set("_throwieinjector", "_tcp", serviceTxtData, txt_records);
    } else if (strcmp(TAG, "sensorcoex") == 0) {
        mdns_service_add(NULL, "_throwiesensor", "_tcp", 6970, NULL, 0);
        mdns_service_txt_set("_throwiesensor", "_tcp", serviceTxtData, txt_records);
    }
}

void wifi_init_sta(const char *TAG, char *ssid, char *password) {
    s_wifi_event_group = xEventGroupCreate();

    ESP_LOGI(TAG, "Attempting to connect to SSID: %s", ssid);

    if (strcmp(password, "NONE") == 0) {
        password = "";
    }

    wifi_config_t wifi_config = {0};

    strncpy((char*)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, password, sizeof(wifi_config.sta.password));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    mdns_advertise(TAG);

    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    // TODO: Specify this only on the injector.
    if (strcmp(TAG, "injector") == 0) {
        CONFIG_CSI_SEND_MAC[3] = base_mac_addr[3];
        CONFIG_CSI_SEND_MAC[4] = base_mac_addr[4];
        CONFIG_CSI_SEND_MAC[5] = base_mac_addr[5];

        ESP_ERROR_CHECK(esp_wifi_set_mac(WIFI_IF_STA, CONFIG_CSI_SEND_MAC));
    }

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id
                        ));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
                        IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip
                        ));

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI("wifi_sta", "wifi_init_sta finished.");

    wait_for_connection();
}
