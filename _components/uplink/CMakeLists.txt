idf_component_register(SRCS "uplink.c"
                       REQUIRES "esp_http_client" "esp-tls" "mbedtls" "json" "esp_timer"
                       INCLUDE_DIRS ".")
