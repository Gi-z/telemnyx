idf_component_register(SRCS "telemnyx_reset.c"
                       REQUIRES "driver" "led_strip" "esp_timer" "store" "uplink" "wifi_sta" "telemnyx_bme280"
                       INCLUDE_DIRS ".")
