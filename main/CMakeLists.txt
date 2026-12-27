idf_component_register(
    SRCS "main.cpp" "devices.cpp" "store.cpp" "zcl_map.cpp" "zigbee_stack.c" "rcp_update.c"
    INCLUDE_DIRS "." "../include"
    PRIV_REQUIRES nightmarenetwork esp-zigbee-lib esp_rcp_update openthread spiffs nvs_flash esp_timer)
