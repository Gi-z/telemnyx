idf_component_register(SRCS "uplink.c"
                       REQUIRES "esp_http_client" "esp-tls" "mbedtls" "json" "esp_timer"
                                "esp_hw_support" "telemetry" "store" "wifi_sta" "runtime_cfg"
                       INCLUDE_DIRS ".")
