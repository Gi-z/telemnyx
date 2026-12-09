idf_component_register(SRCS "main.c"
                    PRIV_REQUIRES "driver" "nvs_flash" "wifi_sta" "sntp_recv" "throwie_nvs" "throwie_bme280" "throwie_pir" "throwie_reset"
                    )
