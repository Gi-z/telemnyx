idf_component_register(SRCS "main.c"
                    PRIV_REQUIRES "throwie_defs" "throwie_control_forwarder" "throwie_ota" "proto" "esp_wifi" "nvs_flash" "wifi_sta" "sntp_recv" "mdns" "throwie_util" "throwie_compression" "throwie_nvs" "throwie_bme280" "throwie_pir" "throwie_reset"
                    )
