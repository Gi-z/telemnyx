# Host (PC) build of the telemetry component and its Unity tests.
# Uses Unity, cJSON and mbedTLS from the pinned ESP-IDF tree, so nothing extra is installed.
#
#   source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
#   cmake -S _components/telemetry/test/host -B build/host-tests
#   cmake --build build/host-tests
#   ./build/host-tests/test_telemetry

cmake_minimum_required(VERSION 3.16)
project(telemetry_host_tests C)

set(CMAKE_C_STANDARD 11)

if(NOT DEFINED ENV{IDF_PATH})
    message(FATAL_ERROR "IDF_PATH is not set. Source esp-idf-v5.4.2/export.sh first.")
endif()
set(IDF_PATH $ENV{IDF_PATH})

set(TELEMETRY_DIR ${CMAKE_CURRENT_LIST_DIR}/../..)
set(REPO_DIR ${TELEMETRY_DIR}/../..)

# mbedTLS (only the crypto library is needed for HMAC-SHA256)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
add_subdirectory(${IDF_PATH}/components/mbedtls/mbedtls ${CMAKE_BINARY_DIR}/mbedtls EXCLUDE_FROM_ALL)

add_executable(test_telemetry
    test_telemetry.c
    ${TELEMETRY_DIR}/telemetry.c
    ${IDF_PATH}/components/json/cJSON/cJSON.c
    ${IDF_PATH}/components/unity/unity/src/unity.c
)

target_include_directories(test_telemetry PRIVATE
    ${TELEMETRY_DIR}
    ${IDF_PATH}/components/json/cJSON
    ${IDF_PATH}/components/unity/unity/src
)

target_compile_definitions(test_telemetry PRIVATE FIXTURES_DIR="${REPO_DIR}/schema/fixtures")
target_compile_options(test_telemetry PRIVATE -Wall -Wextra)
target_link_libraries(test_telemetry PRIVATE mbedcrypto m)
