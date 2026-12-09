idf_component_register(SRCS "throwie_reset.c"
                       REQUIRES "throwie_nvs" "driver" "led_strip" "esp_timer" "throwie_nvs"
                       INCLUDE_DIRS ".")
