idf_component_register(SRCS "main.c"
                    PRIV_REQUIRES "driver" "nvs_flash" "wifi_sta" "sntp_recv" "telemnyx_nvs" "telemnyx_bme280" "telemnyx_pir" "telemnyx_reset" "uplink" "telemetry" "store" "esp_app_format" "runtime_cfg"
                    )
