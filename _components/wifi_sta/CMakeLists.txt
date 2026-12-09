idf_component_register(SRCS "wifi_sta.c"
                       REQUIRES "esp_wifi" "esp_event" "esp_netif" "mdns" "throwie_ota" "throwie_nvs"
                       INCLUDE_DIRS ".")
