# Host (PC) build of the store component and its Unity tests. Runs against a temp folder.
#
#   source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
#   cmake -S _components/store/test/host -B build/store-tests
#   cmake --build build/store-tests
#   ./build/store-tests/test_store

cmake_minimum_required(VERSION 3.16)
project(store_host_tests C)

set(CMAKE_C_STANDARD 11)

if(NOT DEFINED ENV{IDF_PATH})
    message(FATAL_ERROR "IDF_PATH is not set. Source esp-idf-v5.4.2/export.sh first.")
endif()
set(IDF_PATH $ENV{IDF_PATH})

set(STORE_DIR ${CMAKE_CURRENT_LIST_DIR}/../..)

add_executable(test_store
    test_store.c
    ${STORE_DIR}/store.c
    ${IDF_PATH}/components/unity/unity/src/unity.c
)

target_include_directories(test_store PRIVATE
    ${STORE_DIR}
    ${STORE_DIR}/../telemetry
    ${IDF_PATH}/components/unity/unity/src
)

target_compile_options(test_store PRIVATE -Wall -Wextra)
