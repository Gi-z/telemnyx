idf_component_register(SRCS "throwie_control_forwarder.c"
                       REQUIRES "driver" "esp_event" "esp_netif" "throwie_nvs" "throwie_reset"
                       INCLUDE_DIRS ".")
