idf_component_register(SRCS "sntp_recv.c"
                       REQUIRES "esp_event" "nvs_flash" "esp_netif"
                       INCLUDE_DIRS ".")
