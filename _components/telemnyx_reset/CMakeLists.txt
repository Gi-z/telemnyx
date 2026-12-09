idf_component_register(SRCS "telemnyx_reset.c"
                       REQUIRES "telemnyx_nvs" "driver" "led_strip" "esp_timer" "telemnyx_nvs"
                       INCLUDE_DIRS ".")
