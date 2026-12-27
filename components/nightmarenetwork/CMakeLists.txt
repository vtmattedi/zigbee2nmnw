# Builds the library submodule (./src-repo) as an ESP-IDF component. The
# submodule is never edited here: see AGENTS.md at the umbrella root.
set(LIB ${CMAKE_CURRENT_LIST_DIR}/src-repo/src)
file(GLOB_RECURSE NM_SOURCES ${LIB}/*.cpp ${LIB}/*.c)

idf_component_register(
    SRCS ${NM_SOURCES}
    INCLUDE_DIRS ${LIB} ${CMAKE_CURRENT_LIST_DIR}/../../include
    REQUIRES arduinojson cjson mqtt esp_wifi esp_netif esp_event esp_timer esp_http_server
             esp_http_client nvs_flash spiffs app_update esp_driver_uart esp_app_format bootloader_support
             mbedtls lwip esp_hw_support spi_flash esp_partition esp_psram vfs)
target_compile_definitions(${COMPONENT_LIB} PUBLIC ARDUINOJSON_ENABLE_STD_STRING=1)
