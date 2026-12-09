idf_component_register(SRCS "csimsg.pb-c.c" "telemetrymsg.pb-c.c" "bme280reading.pb-c.c" "pirreading.pb-c.c" "wifilogin.pb-c.c"
    INCLUDE_DIRS "."
    REQUIRES protobuf-c
)
