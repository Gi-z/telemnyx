idf_component_register(SRCS "store.c" "store_mount.c"
                       REQUIRES "telemetry" "freertos" "joltwallet__littlefs"
                       INCLUDE_DIRS ".")
