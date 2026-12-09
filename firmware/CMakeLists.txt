cmake_minimum_required(VERSION 3.5)

set(COMPONENTS app_update bootloader bootloader_support driver efuse esp_app_format esp_bootloader_format esp_common esp_hw_support esp_mm esp_partition esp_pm esp_rom esp_system esp_timer esptool_py freertos hal heap log mbedtls newlib partition_table proto protobuf-c riscv soc spi_flash main)
set(EXTRA_COMPONENT_DIRS "../_components")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(throwie-sensorcoex)
