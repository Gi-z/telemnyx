idf_component_register(SRCS "throwie_ota.c"
                       REQUIRES "app_update" "esp_https_ota" "esp_http_client" "mbedtls" "esp-tls" "esp_event" "esp_netif" "esp_partition"
                       INCLUDE_DIRS ".")
